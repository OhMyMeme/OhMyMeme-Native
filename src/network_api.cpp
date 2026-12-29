#include "ohmymeme/network_api.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/product_metadata.h"
#include "ohmymeme/settings_api.h"

#include <windows.h>
#include <winhttp.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace ohmymeme {
namespace {

struct HttpHandleCloser {
    void operator()(void* handle) const {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

using HttpHandle = std::unique_ptr<void, HttpHandleCloser>;

std::string windows_version() {
    using RtlGetVersionFunction = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto get_version = module == nullptr
                                 ? nullptr
                                 : reinterpret_cast<RtlGetVersionFunction>(
                                       GetProcAddress(module, "RtlGetVersion"));
    if (get_version == nullptr) {
        return "unknown";
    }
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (get_version(&version) != 0) {
        return "unknown";
    }
    return std::to_string(version.dwMajorVersion) + "." +
           std::to_string(version.dwMinorVersion) + "." +
           std::to_string(version.dwBuildNumber);
}

std::wstring widen(std::string_view value) {
    if (value.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()),
                                          nullptr, 0);
    if (count <= 0) {
        throw std::runtime_error("invalid UTF-8 value");
    }
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), count);
    return result;
}

std::string narrow(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
        nullptr, nullptr);
    if (count <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), count,
                        nullptr, nullptr);
    return result;
}

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

int hex_value(char value) {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

std::string percent_decode(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] == '%' && index + 2 < value.size()) {
            const int high = hex_value(value[index + 1]);
            const int low = hex_value(value[index + 2]);
            if (high >= 0 && low >= 0) {
                result.push_back(static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        result.push_back(value[index]);
    }
    return result;
}

std::filesystem::path local_path_from(std::string_view input) {
    std::string value(input);
    if (value.starts_with("file://")) {
        value = percent_decode(std::string_view(value).substr(7));
        if (value.starts_with("localhost/")) {
            value.erase(0, 10);
        }
        if (value.size() > 2 && value[0] == '/' && value[2] == ':') {
            value.erase(0, 1);
        }
        const auto path = std::filesystem::path(widen(value));
        return std::filesystem::is_regular_file(path) ? path
                                                      : std::filesystem::path{};
    }
    const auto path = std::filesystem::path(widen(value));
    return path.is_absolute() && std::filesystem::is_regular_file(path)
               ? path
               : std::filesystem::path{};
}

std::string strip_url_modifiers(std::string value) {
    const auto scheme = value.find("://");
    const auto path_start =
        scheme == std::string::npos ? 0 : value.find('/', scheme + 3);
    if (path_start == std::string::npos) {
        return value;
    }
    const auto suffix = value.find_first_of("?#", path_start);
    const auto modifier = value.find('@', path_start);
    if (modifier != std::string::npos &&
        (suffix == std::string::npos || modifier < suffix)) {
        value.erase(modifier, (suffix == std::string::npos ? value.size()
                                                            : suffix) -
                                  modifier);
    }
    return value;
}

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
};

ParsedUrl parse_url(const std::string& url) {
    const auto wide_url = widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &parts) ||
        (parts.nScheme != INTERNET_SCHEME_HTTP &&
         parts.nScheme != INTERNET_SCHEME_HTTPS)) {
        throw std::runtime_error("invalid image URL");
    }
    ParsedUrl result;
    result.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    result.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    result.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    result.port = parts.nPort;
    result.secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    return result;
}

HttpHandle open_session() {
    HttpHandle session(WinHttpOpen(
        L"OhMyMemeNative/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        throw std::runtime_error("failed to initialize WinHTTP");
    }
    WinHttpSetTimeouts(session.get(), 3000, 3000, 15000, 15000);
    return session;
}

DownloadResponse download_url(const std::string& url) {
    const auto parsed = parse_url(url);
    auto session = open_session();
    HttpHandle connection(
        WinHttpConnect(session.get(), parsed.host.c_str(), parsed.port, 0));
    if (!connection) {
        throw std::runtime_error("download connection failed");
    }
    HttpHandle request(WinHttpOpenRequest(
        connection.get(), L"GET", parsed.path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parsed.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        throw std::runtime_error("download failed");
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request.get(),
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        throw std::runtime_error("download returned HTTP " +
                                 std::to_string(status));
    }
    std::wstring content_type(256, L'\0');
    DWORD content_type_size =
        static_cast<DWORD>(content_type.size() * sizeof(wchar_t));
    if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_TYPE,
                            WINHTTP_HEADER_NAME_BY_INDEX, content_type.data(),
                            &content_type_size, WINHTTP_NO_HEADER_INDEX)) {
        content_type.resize(content_type_size / sizeof(wchar_t));
        while (!content_type.empty() && content_type.back() == L'\0') {
            content_type.pop_back();
        }
    } else {
        content_type.clear();
    }
    DownloadResponse response;
    response.content_type = narrow(content_type);
    std::array<unsigned char, 65536> buffer{};
    while (true) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) {
            throw std::runtime_error("download response read failed");
        }
        if (read == 0) {
            break;
        }
        response.bytes.insert(response.bytes.end(), buffer.begin(),
                              buffer.begin() + read);
    }
    return response;
}

nlohmann::json check_connectivity() {
    constexpr std::array<std::string_view, 2> urls = {
        "http://baidu.com/", "https://www.baidu.com/"};
    for (const auto url : urls) {
        const auto started = std::chrono::steady_clock::now();
        try {
            const auto parsed = parse_url(std::string(url));
            auto session = open_session();
            WinHttpSetTimeouts(session.get(), 3000, 3000, 3000, 3000);
            HttpHandle connection(WinHttpConnect(
                session.get(), parsed.host.c_str(), parsed.port, 0));
            HttpHandle request(connection ? WinHttpOpenRequest(
                                               connection.get(), L"HEAD",
                                               parsed.path.c_str(), nullptr,
                                               WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               parsed.secure ? WINHTTP_FLAG_SECURE
                                                             : 0)
                                          : nullptr);
            if (request && WinHttpSendRequest(
                               request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request.get(), nullptr)) {
                const auto elapsed = std::chrono::duration_cast<
                    std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                               started);
                return {{"ok", true},
                        {"latency", std::to_string(elapsed.count()) + "ms"}};
            }
        } catch (...) {
        }
    }
    return {{"ok", false}, {"latency", ""}};
}

void write_debug_log(const std::string& message, const std::string& level) {
    write_diagnostic_log("frontend", message, level);
}

nlohmann::json export_logs(const NetworkApiCallbacks& callbacks,
                           const SettingsStore& settings) {
    if (!callbacks.choose_log_output) {
        return {{"ok", false}, {"error", "no window"}};
    }
    const auto lines = diagnostic_log_lines();
    const auto destination = callbacks.choose_log_output();
    if (destination.empty()) {
        return {{"ok", false}, {"error", "cancelled"}};
    }
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        return {{"ok", false}, {"error", "failed to open log file"}};
    }
    output << "OhMyMeme Native diagnostics\n";
    output << "version=" << product::version << "\n";
    output << "windows_version=" << windows_version() << "\n";
    output << "architecture=x64\n";
    output << "sync_type="
           << sanitize_diagnostic_text(
                  settings.get().value("sync_type", std::string()))
           << "\n";
    if (callbacks.diagnostic_state) {
        output << "sync_state="
               << sanitize_diagnostic_text(callbacks.diagnostic_state().dump())
               << "\n";
    }
    output << "events=" << lines.size() << "\n";
    for (const auto& line : lines) {
        output << line << '\n';
    }
    output.flush();
    const auto write_failed = !output;
    output.close();
    if (write_failed || output.fail()) {
        return {{"ok", false}, {"error", "failed to write log file"}};
    }
    return {{"ok", true},
            {"path", narrow(destination.wstring())},
            {"count", lines.size()}};
}

std::string extension_from(const std::string& url,
                           const std::string& content_type) {
    const auto end = url.find_first_of("?#");
    const auto path = url.substr(0, end);
    auto extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char value) {
                       return static_cast<char>(std::tolower(value));
                   });
    constexpr std::array<std::string_view, 6> allowed = {
        ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp"};
    if (std::find(allowed.begin(), allowed.end(), extension) != allowed.end()) {
        return extension;
    }
    auto type = content_type.substr(0, content_type.find(';'));
    if (type == "image/gif") {
        return ".gif";
    }
    if (type == "image/jpeg") {
        return ".jpg";
    }
    if (type == "image/webp") {
        return ".webp";
    }
    if (type == "image/bmp") {
        return ".bmp";
    }
    return ".png";
}

nlohmann::json import_one(Database& database,
                          const std::filesystem::path& cache_directory,
                          const std::filesystem::path& manifest_path,
                          const std::filesystem::path& path) {
    const auto result =
        import_meme_files(database, cache_directory, {{path, {}}});
    if (result.at("ids").empty()) {
        return {{"ok", false}, {"error", "导入失败"}};
    }
    build_manifest(database, cache_directory, manifest_path);
    return {{"ok", true}, {"id", result.at("ids").at(0)}};
}

}  // namespace

void bind_network_api(BridgeDispatcher& bridge, Database& database,
                      SettingsStore& settings,
                      const std::filesystem::path& cache_directory,
                      const std::filesystem::path& manifest_path,
                      const NetworkApiCallbacks& callbacks,
                      bool include_main_methods) {
    bridge.bind("check_connectivity", [callbacks](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "check_connectivity takes no arguments");
        }
        return callbacks.check_connectivity ? callbacks.check_connectivity()
                                            : check_connectivity();
    });
    if (callbacks.choose_log_output) {
        bridge.bind("export_logs", [callbacks, &settings](const auto& args) {
            if (!args.empty()) {
                throw std::invalid_argument("export_logs takes no arguments");
            }
            return export_logs(callbacks, settings);
        });
    }
    bridge.bind("log", [callbacks](const auto& args) {
        if (args.empty() || args.size() > 2 || !args.at(0).is_string() ||
            (args.size() == 2 && !args.at(1).is_string())) {
            throw std::invalid_argument("log has invalid arguments");
        }
        const auto message = args.at(0).get<std::string>();
        const auto level = args.size() == 2 ? args.at(1).get<std::string>()
                                            : std::string("info");
        if (callbacks.log) {
            callbacks.log(message, level);
        } else {
            write_debug_log(message, level);
        }
        return nlohmann::json(nullptr);
    });
    if (!include_main_methods) {
        return;
    }
    bridge.bind(
        "download_original_image",
        [&database, &settings, cache_directory, manifest_path,
         callbacks](const auto& args) {
            if (args.size() != 1 || !args.at(0).is_string()) {
                throw std::invalid_argument(
                    "download_original_image has invalid arguments");
            }
            const auto input = trim(args.at(0).get<std::string>());
            const auto local = local_path_from(input);
            if (!local.empty()) {
                auto result = import_one(database, cache_directory,
                                         manifest_path, local);
                if (result.value("ok", false) && callbacks.memes_changed) {
                    callbacks.memes_changed();
                }
                return result;
            }
            if (!settings.get().value("try_original_image", false)) {
                return nlohmann::json{{"ok", false},
                                      {"error", "功能未启用"}};
            }
            const auto connectivity = callbacks.check_connectivity
                                          ? callbacks.check_connectivity()
                                          : check_connectivity();
            if (!connectivity.value("ok", false)) {
                return nlohmann::json{{"ok", false},
                                      {"error", "无网络连接"}};
            }
            const auto url = strip_url_modifiers(input);
            std::filesystem::path temporary;
            std::filesystem::path final_path;
            try {
                const auto response = callbacks.download
                                          ? callbacks.download(url)
                                          : download_url(url);
                temporary = std::filesystem::temp_directory_path() /
                            (L"OhMyMemeNativeDownload-" +
                             std::to_wstring(GetCurrentProcessId()) + L"-" +
                             std::to_wstring(GetTickCount64()) + L".download");
                std::ofstream output(temporary,
                                     std::ios::binary | std::ios::trunc);
                output.write(
                    reinterpret_cast<const char*>(response.bytes.data()),
                    static_cast<std::streamsize>(response.bytes.size()));
                output.close();
                if (!output) {
                    throw std::runtime_error("failed to save image download");
                }
                final_path = temporary.wstring() +
                             widen(extension_from(url, response.content_type));
                std::filesystem::rename(temporary, final_path);
                const auto result = import_one(database, cache_directory,
                                               manifest_path, final_path);
                std::error_code error;
                std::filesystem::remove(final_path, error);
                if (result.value("ok", false) && callbacks.memes_changed) {
                    callbacks.memes_changed();
                }
                return result;
            } catch (const std::exception& error) {
                std::error_code cleanup_error;
                if (!temporary.empty()) {
                    std::filesystem::remove(temporary, cleanup_error);
                }
                if (!final_path.empty()) {
                    std::filesystem::remove(final_path, cleanup_error);
                }
                return nlohmann::json{{"ok", false},
                                      {"error", error.what()}};
            }
        });
}

}  // namespace ohmymeme
