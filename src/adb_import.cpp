#include "ohmymeme/adb_import.h"

#include "ohmymeme/bridge_dispatcher.h"

#include <windows.h>

#include <curl/curl.h>
#include <mz.h>
#include <mz_os.h>
#include <unzip.h>
#include <zip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace ohmymeme {
namespace {

constexpr char kAdbUrl[] =
    "https://googledownloads.cn/android/repository/"
    "platform-tools-latest-windows.zip";
constexpr char kRemoteFavorite[] =
    "/storage/emulated/0/Android/data/com.tencent.mobileqq/Tencent/"
    "QQ_Favorite";

std::string utf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr,
                                         0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring wide(std::string_view value) {
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr,
                                         0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::wstring quote_argument(std::wstring_view value) {
    std::wstring result = L"\"";
    for (const auto character : value) {
        if (character == L'\"') {
            result += L"\\\"";
        } else {
            result += character;
        }
    }
    result += L"\"";
    return result;
}

struct DownloadContext {
    std::ofstream output;
    std::function<void(int)> progress;
    std::function<bool()> cancelled;
};

struct UnzipArchive {
    explicit UnzipArchive(unzFile value) : value(value) {}
    ~UnzipArchive() { close(); }

    UnzipArchive(const UnzipArchive&) = delete;
    UnzipArchive& operator=(const UnzipArchive&) = delete;

    int close() {
        const auto current = std::exchange(value, nullptr);
        return current == nullptr ? UNZ_OK : unzClose(current);
    }

    unzFile value = nullptr;
};

struct ZipArchive {
    explicit ZipArchive(zipFile value) : value(value) {}
    ~ZipArchive() { close(); }

    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;

    int close() {
        const auto current = std::exchange(value, nullptr);
        return current == nullptr ? ZIP_OK : zipClose(current, nullptr);
    }

    zipFile value = nullptr;
};

struct ZipEntry {
    explicit ZipEntry(zipFile archive) : archive(archive) {}
    ~ZipEntry() { close(); }

    ZipEntry(const ZipEntry&) = delete;
    ZipEntry& operator=(const ZipEntry&) = delete;

    int close() {
        if (!open) {
            return ZIP_OK;
        }
        open = false;
        return zipCloseFileInZip(archive);
    }

    zipFile archive = nullptr;
    bool open = true;
};

size_t write_download(void* data, size_t size, size_t count, void* opaque) {
    auto* context = static_cast<DownloadContext*>(opaque);
    const auto bytes = size * count;
    context->output.write(static_cast<const char*>(data),
                          static_cast<std::streamsize>(bytes));
    return context->output ? bytes : 0;
}

int progress_download(void* opaque, curl_off_t total, curl_off_t now,
                      curl_off_t, curl_off_t) {
    auto* context = static_cast<DownloadContext*>(opaque);
    if (context->progress && total > 0) {
        context->progress(static_cast<int>(now * 100 / total));
    }
    return context->cancelled && context->cancelled() ? 1 : 0;
}

bool is_device_line(std::string_view line) {
    if (line.empty() || line.starts_with("List of devices")) {
        return false;
    }
    const auto tab = line.find('\t');
    if (tab == std::string_view::npos) {
        return false;
    }
    const auto status = line.substr(tab + 1);
    return status.starts_with("device") && !status.starts_with("device-");
}

std::filesystem::path unique_temp_path(std::wstring_view prefix,
                                       std::wstring_view extension) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           (std::wstring(prefix) + std::to_wstring(stamp) +
            std::wstring(extension));
}

}  // namespace

std::string detect_adb_image_extension(const std::string& bytes) {
    if (bytes.size() >= 4 && bytes.compare(0, 4, "\x89PNG", 4) == 0) {
        return ".png";
    }
    if (bytes.size() >= 2 && bytes.compare(0, 2, "\xff\xd8", 2) == 0) {
        return ".jpg";
    }
    if (bytes.size() >= 6 &&
        (bytes.compare(0, 6, "GIF87a", 6) == 0 ||
         bytes.compare(0, 6, "GIF89a", 6) == 0)) {
        return ".gif";
    }
    if (bytes.size() >= 12 && bytes.compare(0, 4, "RIFF", 4) == 0 &&
        bytes.compare(8, 4, "WEBP", 4) == 0) {
        return ".webp";
    }
    if (bytes.size() >= 2 && bytes.compare(0, 2, "BM", 2) == 0) {
        return ".bmp";
    }
    return {};
}

std::filesystem::path default_adb_directory() {
    wchar_t buffer[32768]{};
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer,
                                           static_cast<DWORD>(std::size(buffer)));
    const bool valid =
        length > 0 && length < static_cast<DWORD>(std::size(buffer));
    const auto base = valid
                          ? std::filesystem::path(
                                std::wstring(buffer, buffer + length))
                          : std::filesystem::temp_directory_path();
    return base / L"OhMyMemeNative" / L".adb";
}

AdbImportService::AdbImportService(std::filesystem::path data_directory)
    : data_directory_(std::move(data_directory)),
      state_({{"status", "idle"},
              {"progress", 0},
              {"message", ""},
              {"error", ""},
              {"zip_path", ""},
              {"dl_progress", 0}}) {}

AdbImportService::~AdbImportService() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::scoped_lock lock(mutex_);
        std::error_code error;
        std::filesystem::remove(pending_zip_, error);
        pending_zip_.clear();
    }
}

void AdbImportService::set_state(const nlohmann::json& values) {
    std::scoped_lock lock(mutex_);
    for (const auto& [key, value] : values.items()) {
        state_[key] = value;
    }
}

nlohmann::json AdbImportService::progress() const {
    std::scoped_lock lock(mutex_);
    return state_;
}

void AdbImportService::cancel() {
    cancel_requested_ = true;
    set_state({{"status", "cancelled"}, {"message", "已取消"}});
}

bool AdbImportService::start() {
    {
        std::scoped_lock lock(mutex_);
        const auto status = state_.value("status", std::string());
        if (status == "downloading_adb" || status == "starting_adb" ||
            status == "waiting_device" || status == "pulling" ||
            status == "processing") {
            return false;
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::scoped_lock lock(mutex_);
        std::error_code error;
        std::filesystem::remove(pending_zip_, error);
        pending_zip_.clear();
    }
    cancel_requested_ = false;
    set_state({{"status", "downloading_adb"},
               {"progress", 0},
               {"message", "检查 ADB..."},
               {"error", ""},
               {"zip_path", ""},
               {"dl_progress", 0}});
    try {
        worker_ = std::jthread([this] { worker(); });
    } catch (...) {
        set_state({{"status", "error"}, {"error", "无法启动 ADB 任务"}});
        return false;
    }
    return true;
}

bool AdbImportService::run_adb(const std::vector<std::wstring>& arguments,
                               std::string& output, std::string& error,
                               int timeout_seconds) {
    output.clear();
    error.clear();
    std::wstring command = quote_argument(adb_executable_.wstring());
    for (const auto& argument : arguments) {
        command += L" ";
        command += quote_argument(argument);
    }
    std::vector<wchar_t> command_line(command.begin(), command.end());
    command_line.push_back(L'\0');
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &attributes, 0)) {
        error = "无法创建 ADB 输出管道";
        return false;
    }
    HANDLE null_input = CreateFileW(
        L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (null_input == INVALID_HANDLE_VALUE) {
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        error = "无法创建 ADB 输入句柄";
        return false;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = null_input;
    startup.hStdOutput = write_pipe;
    startup.hStdError = write_pipe;
    PROCESS_INFORMATION process{};
    const DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                        CREATE_NEW_PROCESS_GROUP;
    const BOOL created = CreateProcessW(nullptr, command_line.data(), nullptr,
                                         nullptr, TRUE, flags, nullptr, nullptr,
                                         &startup, &process);
    CloseHandle(null_input);
    CloseHandle(write_pipe);
    if (!created) {
        CloseHandle(read_pipe);
        error = "启动 ADB 失败";
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(timeout_seconds);
    std::array<char, 4096> buffer{};
    DWORD available = 0;
    while (true) {
        if (cancel_requested_) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            error = "已取消";
            break;
        }
        const auto wait = WaitForSingleObject(process.hProcess, 100);
        if (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) &&
            available > 0) {
            DWORD read = 0;
            const auto amount = std::min<DWORD>(
                available, static_cast<DWORD>(buffer.size()));
            if (ReadFile(read_pipe, buffer.data(), amount, &read, nullptr) &&
                read > 0) {
                output.append(buffer.data(), read);
            }
        }
        if (wait == WAIT_OBJECT_0) {
            break;
        }
        if (wait == WAIT_FAILED || std::chrono::steady_clock::now() > deadline) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            error = "ADB 命令超时";
            break;
        }
    }
    while (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) &&
           available > 0) {
        DWORD read = 0;
        const auto amount = std::min<DWORD>(
            available, static_cast<DWORD>(buffer.size()));
        if (!ReadFile(read_pipe, buffer.data(), amount, &read, nullptr) ||
            read == 0) {
            break;
        }
        output.append(buffer.data(), read);
    }
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(read_pipe);
    if (exit_code != 0 && error.empty() && !cancel_requested_) {
        error = output.empty() ? "ADB 命令执行失败" : output.substr(0, 500);
    }
    return exit_code == 0 && !cancel_requested_;
}

bool AdbImportService::find_or_download_adb(std::filesystem::path& executable) {
    const auto directory = data_directory_ / L".adb";
    executable = directory / L"platform-tools" / L"adb.exe";
    if (std::filesystem::is_regular_file(executable)) {
        return true;
    }
    std::wstring path_buffer(32768, L'\0');
    const DWORD found = SearchPathW(nullptr, L"adb.exe", nullptr,
                                    static_cast<DWORD>(path_buffer.size()),
                                    path_buffer.data(), nullptr);
    if (found > 0 && found < static_cast<DWORD>(path_buffer.size())) {
        path_buffer.resize(found);
        executable = path_buffer;
        return true;
    }
    if (download_adb(directory / L"platform-tools.zip")) {
        return std::filesystem::is_regular_file(executable);
    }
    return false;
}

bool AdbImportService::download_adb(const std::filesystem::path& destination) {
    std::error_code error;
    std::filesystem::create_directories(destination.parent_path(), error);
    if (error) {
        return false;
    }
    DownloadContext context;
    context.progress = [this](int value) {
        set_state({{"dl_progress", value},
                   {"message", "正在下载 ADB..."}});
    };
    context.cancelled = [this] { return cancel_requested_.load(); };
    context.output.open(destination, std::ios::binary | std::ios::trunc);
    if (!context.output) {
        return false;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        context.output.close();
        std::filesystem::remove(destination, error);
        return false;
    }
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        context.output.close();
        std::filesystem::remove(destination, error);
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, kAdbUrl);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "OhMyMemeNative/0.1");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_download);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_download);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    const auto result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    context.output.close();
    if (result != CURLE_OK || cancel_requested_) {
        std::filesystem::remove(destination, error);
        return false;
    }
    set_state({{"message", "正在解压 ADB..."}, {"dl_progress", 100}});
    const bool extracted = extract_zip(destination, destination.parent_path());
    std::filesystem::remove(destination, error);
    return extracted;
}

bool AdbImportService::extract_zip(
    const std::filesystem::path& archive_path,
    const std::filesystem::path& destination) {
    const auto archive_path_utf8 = utf8(archive_path.wstring());
    if (archive_path_utf8.empty()) {
        return false;
    }
    UnzipArchive archive(unzOpen64(archive_path_utf8.c_str()));
    if (archive.value == nullptr) {
        return false;
    }
    bool success = true;
    std::array<char, 65536> buffer{};
    int current = unzGoToFirstFile(archive.value);
    while (current == UNZ_OK && !cancel_requested_) {
        unz_file_info64 info{};
        std::array<char, 4096> name_buffer{};
        if (unzGetCurrentFileInfo64(archive.value, &info, name_buffer.data(),
                                    static_cast<unsigned long>(name_buffer.size()),
                                    nullptr, 0, nullptr, 0) != UNZ_OK) {
            success = false;
            break;
        }
        if (info.size_filename == 0 ||
            info.size_filename >=
                static_cast<unsigned long>(name_buffer.size())) {
            success = false;
            break;
        }
        const std::string archive_name(name_buffer.data());
        const std::filesystem::path relative = wide(archive_name);
        if (relative.empty() || relative.is_absolute()) {
            success = false;
            break;
        }
        const auto output = (destination / relative).lexically_normal();
        const auto normalized_root = destination.lexically_normal();
        const auto relative_check = output.lexically_relative(normalized_root);
        if (relative_check.empty() || relative_check.native().starts_with(L"..")) {
            success = false;
            break;
        }
        std::error_code error;
        if (!archive_name.empty() && archive_name.back() == '/') {
            std::filesystem::create_directories(output, error);
        } else {
            std::filesystem::create_directories(output.parent_path(), error);
            if (!error && unzOpenCurrentFile(archive.value) == UNZ_OK) {
                std::ofstream file(output, std::ios::binary | std::ios::trunc);
                int read = 0;
                while (file &&
                       (read = unzReadCurrentFile(
                            archive.value, buffer.data(),
                            static_cast<uint32_t>(buffer.size()))) > 0) {
                    file.write(buffer.data(), read);
                }
                const int close_result = unzCloseCurrentFile(archive.value);
                if (!file || read < 0 || close_result != UNZ_OK) {
                    success = false;
                }
            } else {
                success = false;
            }
        }
        if (error || !success) {
            success = false;
            break;
        }
        current = unzGoToNextFile(archive.value);
    }
    if (current != UNZ_END_OF_LIST_OF_FILE && current != UNZ_OK) {
        success = false;
    }
    if (archive.close() != UNZ_OK) {
        success = false;
    }
    if (!success || cancel_requested_) {
        std::error_code error;
        std::filesystem::remove_all(destination / L"platform-tools", error);
    }
    return success && !cancel_requested_;
}

bool AdbImportService::package_zip(const std::filesystem::path& source,
                                   const std::filesystem::path& destination) {
    std::error_code cleanup_error;
    try {
        if (cancel_requested_) {
            return false;
        }
        const auto destination_utf8 = utf8(destination.wstring());
        if (destination_utf8.empty()) {
            return false;
        }
        ZipArchive archive(
            zipOpen64(destination_utf8.c_str(), APPEND_STATUS_CREATE));
        if (archive.value == nullptr) {
            return false;
        }
        bool success = true;
        std::array<char, 65536> buffer{};
        std::error_code iterator_error;
        std::filesystem::directory_iterator iterator(source, iterator_error);
        const std::filesystem::directory_iterator end;
        while (!iterator_error && iterator != end) {
            if (cancel_requested_) {
                success = false;
                break;
            }
            const auto entry = *iterator;
            if (entry.is_regular_file(iterator_error) && !iterator_error) {
                std::ifstream input(entry.path(), std::ios::binary);
                const auto name = utf8(entry.path().filename().wstring());
                if (!input || name.empty() ||
                    zipOpenNewFileInZip4_64(
                        archive.value, name.c_str(), nullptr, nullptr, 0,
                        nullptr, 0, nullptr, Z_DEFLATED,
                        Z_DEFAULT_COMPRESSION, 0, MAX_WBITS, DEF_MEM_LEVEL,
                        Z_DEFAULT_STRATEGY, nullptr, 0, MZ_VERSION_MADEBY,
                        MZ_ZIP_FLAG_UTF8, 0) != ZIP_OK) {
                    success = false;
                    break;
                }
                ZipEntry zip_entry(archive.value);
                while (input && !cancel_requested_) {
                    input.read(buffer.data(),
                               static_cast<std::streamsize>(buffer.size()));
                    const auto count = input.gcount();
                    if (count > 0 &&
                        zipWriteInFileInZip(
                            archive.value, buffer.data(),
                            static_cast<uint32_t>(count)) != ZIP_OK) {
                        success = false;
                        break;
                    }
                }
                if (cancel_requested_ || !input.eof() ||
                    zip_entry.close() != ZIP_OK) {
                    success = false;
                }
                if (!success) {
                    break;
                }
            }
            iterator.increment(iterator_error);
        }
        const auto close_result = archive.close();
        if (iterator_error || close_result != ZIP_OK) {
            success = false;
        }
        if (!success || cancel_requested_) {
            std::filesystem::remove(destination, cleanup_error);
            return false;
        }
        return true;
    } catch (...) {
        std::filesystem::remove(destination, cleanup_error);
        return false;
    }
}

void AdbImportService::worker() {
    std::filesystem::path staging;
    try {
        std::filesystem::path adb;
        if (!find_or_download_adb(adb)) {
            if (cancel_requested_) {
                return;
            }
            set_state({{"status", "error"},
                       {"error", "ADB 下载失败，请手动放入 .adb 文件夹"}});
            return;
        }
        adb_executable_ = adb;
        if (cancel_requested_) {
            return;
        }
        set_state({{"status", "starting_adb"},
                   {"progress", 10},
                   {"message", "正在启动 ADB 服务..."}});
        std::string output;
        std::string error;
        if (!run_adb({L"start-server"}, output, error, 10)) {
            if (cancel_requested_) {
                return;
            }
            set_state({{"status", "error"},
                       {"error", error.empty() ? "ADB 启动失败" : error}});
            return;
        }
        set_state({{"status", "waiting_device"},
                   {"progress", 20},
                   {"message", "请连接手机并开启 USB 调试"}});
        bool detected = false;
        const auto device_deadline = std::chrono::steady_clock::now() +
                                     std::chrono::seconds(300);
        while (!cancel_requested_ &&
               std::chrono::steady_clock::now() < device_deadline) {
            output.clear();
            error.clear();
            if (run_adb({L"devices"}, output, error, 5)) {
                std::istringstream lines(output);
                std::string line;
                while (std::getline(lines, line)) {
                    if (is_device_line(line)) {
                        detected = true;
                        break;
                    }
                }
            }
            if (detected) {
                break;
            }
            for (int delay = 0; delay < 20 && !cancel_requested_; ++delay) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        if (!detected && !cancel_requested_) {
            set_state({{"status", "error"},
                       {"error", "未检测到设备，请确认手机已连接并开启 USB 调试"}});
            return;
        }
        if (cancel_requested_) {
            return;
        }
        set_state({{"status", "pulling"},
                   {"progress", 30},
                   {"message", "正在拉取 QQ 缓存文件..."}});
        staging = unique_temp_path(L"OhMyMemeNativeQQ-", L"");
        std::error_code fs_error;
        std::filesystem::create_directories(staging, fs_error);
        if (fs_error ||
            !run_adb({L"shell", L"ls", wide(kRemoteFavorite)}, output, error,
                     10) ||
            !run_adb({L"pull", wide(kRemoteFavorite), staging.wstring()},
                     output, error, 180)) {
            std::filesystem::remove_all(staging, fs_error);
            if (cancel_requested_) {
                return;
            }
            set_state({{"status", "error"},
                       {"error", error.empty() ? "拉取文件失败，请检查 USB 连接"
                                                 : error}});
            return;
        }
        set_state({{"status", "processing"},
                   {"progress", 60},
                   {"message", "正在识别文件格式..."}});
        auto source = staging / L"QQ_Favorite";
        if (!std::filesystem::is_directory(source)) {
            source = staging;
        }
        int count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(source)) {
            if (cancel_requested_) {
                break;
            }
            if (!entry.is_regular_file()) {
                continue;
            }
            ++count;
            if (entry.path().extension().empty()) {
                std::ifstream input(entry.path(), std::ios::binary);
                std::array<char, 12> header{};
                input.read(header.data(),
                           static_cast<std::streamsize>(header.size()));
                const std::string bytes(header.data(),
                                        static_cast<std::size_t>(input.gcount()));
                const auto extension = detect_adb_image_extension(bytes);
                if (!extension.empty()) {
                    std::filesystem::rename(entry.path(),
                                            entry.path().wstring() + wide(extension),
                                            fs_error);
                }
            }
        }
        if (cancel_requested_) {
            std::filesystem::remove_all(staging, fs_error);
            return;
        }
        set_state({{"status", "processing"},
                   {"progress", 80},
                   {"message", "正在打包 ZIP..."}});
        const auto zip_path = unique_temp_path(L"QQ_Favorite_", L".zip");
        if (!package_zip(source, zip_path)) {
            std::filesystem::remove_all(staging, fs_error);
            if (cancel_requested_) {
                std::filesystem::remove(zip_path, fs_error);
                return;
            }
            set_state({{"status", "error"}, {"error", "打包失败"}});
            return;
        }
        if (cancel_requested_) {
            std::filesystem::remove(zip_path, fs_error);
            std::filesystem::remove_all(staging, fs_error);
            return;
        }
        std::filesystem::remove_all(staging, fs_error);
        {
            std::scoped_lock lock(mutex_);
            pending_zip_ = zip_path;
        }
        set_state({{"status", "done"},
                   {"progress", 100},
                   {"message", "导入完成，请选择保存位置"},
                   {"zip_path", utf8(zip_path.wstring())},
                   {"count", count}});
    } catch (const std::exception& error) {
        std::error_code cleanup_error;
        if (!staging.empty()) {
            std::filesystem::remove_all(staging, cleanup_error);
        }
        if (cancel_requested_) {
            return;
        }
        set_state({{"status", "error"}, {"error", error.what()}});
    }
}

nlohmann::json AdbImportService::save_zip(const AdbImportCallbacks& callbacks) {
    std::filesystem::path source;
    {
        std::scoped_lock lock(mutex_);
        source = pending_zip_;
    }
    if (source.empty() || !std::filesystem::is_regular_file(source)) {
        return {{"ok", false}, {"error", "没有可保存的 ZIP"}};
    }
    if (!callbacks.choose_output) {
        return {{"ok", false}, {"error", "未配置保存对话框"}};
    }
    const auto destination = callbacks.choose_output(source);
    if (destination.empty()) {
        return {{"ok", false}, {"error", "cancelled"}};
    }
    std::error_code error;
    std::filesystem::copy_file(source, destination,
                               std::filesystem::copy_options::overwrite_existing,
                               error);
    if (error) {
        return {{"ok", false}, {"error", error.message()}};
    }
    std::filesystem::remove(source, error);
    {
        std::scoped_lock lock(mutex_);
        pending_zip_.clear();
    }
    set_state({{"status", "idle"},
               {"progress", 0},
               {"message", ""},
               {"error", ""},
               {"zip_path", ""},
               {"dl_progress", 0}});
    return {{"ok", true}, {"path", utf8(destination.wstring())}};
}

void bind_adb_import_api(BridgeDispatcher& bridge, AdbImportService& service,
                         const AdbImportCallbacks& callbacks) {
    bridge.bind("start_qq_import", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("start_qq_import expects no arguments");
        }
        return nlohmann::json{{"ok", service.start()}};
    });
    bridge.bind("get_qq_import_progress", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "get_qq_import_progress expects no arguments");
        }
        return service.progress();
    });
    bridge.bind("cancel_qq_import", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("cancel_qq_import expects no arguments");
        }
        service.cancel();
        return nlohmann::json(nullptr);
    });
    bridge.bind("save_qq_zip", [&service, callbacks](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("save_qq_zip expects no arguments");
        }
        return service.save_zip(callbacks);
    });
    bridge.bind("open_adb_folder", [callbacks](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("open_adb_folder expects no arguments");
        }
        return nlohmann::json(callbacks.open_folder && callbacks.open_folder());
    });
    bridge.bind("open_adb_help", [callbacks](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("open_adb_help expects no arguments");
        }
        return nlohmann::json(callbacks.open_help && callbacks.open_help());
    });
}

}  // namespace ohmymeme
