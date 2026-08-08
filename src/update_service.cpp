#include "ohmymeme/update_service.h"

#include "ohmymeme/product_metadata.h"

#include <windows.h>
#include <shellapi.h>
#include <softpub.h>
#include <winhttp.h>
#include <wintrust.h>

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ohmymeme {
namespace {

constexpr char kLatestUrl[] =
    "https://api.github.com/repos/TNTXZ/OhMyMeme/releases/latest";
constexpr char kReleaseListUrl[] =
    "https://api.github.com/repos/TNTXZ/OhMyMeme/releases?per_page=20";
constexpr std::array<std::string_view, 4> kMirrors = {
    "https://github.dpik.top/", "https://gh.dpik.top/",
    "https://gh-proxy.org/", "https://proxy.starsfire.top/-----"};
constexpr std::string_view kTrustedAssetPrefix =
    "https://github.com/TNTXZ/OhMyMeme/releases/download/";
constexpr std::uint64_t kMaxMetadataBytes = 4ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaxChecksumBytes = 64ULL * 1024ULL;
constexpr std::uint64_t kMaxInstallerBytes = 64ULL * 1024ULL * 1024ULL;

struct HttpHandleCloser {
    void operator()(void* handle) const {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

using HttpHandle = std::unique_ptr<void, HttpHandleCloser>;

std::wstring widen(std::string_view value) {
    if (value.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()),
                                          nullptr, 0);
    if (count <= 0) {
        throw std::runtime_error("invalid UTF-8 URL");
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
    std::string result(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), count,
                        nullptr, nullptr);
    return result;
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return value;
}

bool is_sha256(std::string_view value) {
    return value.size() == 64 &&
           std::all_of(value.begin(), value.end(), [](unsigned char character) {
               return std::isxdigit(character) != 0;
           });
}

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        return {};
    }
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto size = input.gcount();
        if (size > 0 &&
            EVP_DigestUpdate(context.get(), buffer.data(),
                             static_cast<std::size_t>(size)) != 1) {
            return {};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_size) != 1) {
        return {};
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_size; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

bool verify_authenticode_publisher(const std::filesystem::path& path,
                                   const std::string& expected_publisher) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();

    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG verified = WinVerifyTrust(nullptr, &action, &trust);
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &trust);
    if (verified != ERROR_SUCCESS) {
        return false;
    }

    HCERTSTORE store = nullptr;
    HCRYPTMSG message = nullptr;
    DWORD encoding = 0;
    DWORD content = 0;
    DWORD format = 0;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(),
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &content,
                          &format, &store, &message, nullptr)) {
        return false;
    }

    DWORD signer_size = 0;
    bool matches = false;
    if (CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr,
                         &signer_size) &&
        signer_size > 0) {
        std::vector<unsigned char> signer_bytes(signer_size);
        if (CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0,
                             signer_bytes.data(), &signer_size)) {
            const auto* signer = reinterpret_cast<CMSG_SIGNER_INFO*>(
                signer_bytes.data());
            CERT_INFO certificate_info{};
            certificate_info.Issuer = signer->Issuer;
            certificate_info.SerialNumber = signer->SerialNumber;
            PCCERT_CONTEXT certificate = CertFindCertificateInStore(
                store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                CERT_FIND_SUBJECT_CERT, &certificate_info, nullptr);
            if (certificate != nullptr) {
                const DWORD name_size = CertGetNameStringW(
                    certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr,
                    nullptr, 0);
                if (name_size > 1) {
                    std::wstring name(name_size, L'\0');
                    CertGetNameStringW(certificate,
                                       CERT_NAME_SIMPLE_DISPLAY_TYPE, 0,
                                       nullptr, name.data(), name_size);
                    name.resize(name_size - 1);
                    matches = narrow(name) == expected_publisher;
                }
                CertFreeCertificateContext(certificate);
            }
        }
    }
    if (message != nullptr) {
        CryptMsgClose(message);
    }
    if (store != nullptr) {
        CertCloseStore(store, 0);
    }
    return matches;
}

std::vector<unsigned char> request_bytes(
    const std::string& url,
    const std::function<void(std::uint64_t, std::uint64_t)>& on_progress = {},
    std::uint64_t max_bytes = kMaxMetadataBytes) {
    const auto wide_url = widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &parts)) {
        throw std::runtime_error("invalid download URL");
    }
    if (parts.nScheme != INTERNET_SCHEME_HTTPS) {
        throw std::runtime_error("update URL must use HTTPS");
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    HttpHandle session(WinHttpOpen(
        L"OhMyMemeNative/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        throw std::runtime_error("failed to initialize WinHTTP");
    }
    WinHttpSetTimeouts(session.get(), 10000, 10000, 30000, 30000);
    HttpHandle connection(
        WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection) {
        throw std::runtime_error("failed to connect update server");
    }
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS
                            ? WINHTTP_FLAG_SECURE
                            : 0;
    HttpHandle request(WinHttpOpenRequest(
        connection.get(), L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        throw std::runtime_error("update request failed");
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request.get(),
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        throw std::runtime_error("update server returned HTTP " +
                                 std::to_string(status));
    }
    std::uint64_t total = 0;
    DWORD content_length = 0;
    DWORD length_size = sizeof(content_length);
    if (WinHttpQueryHeaders(
            request.get(),
            WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &content_length, &length_size,
            WINHTTP_NO_HEADER_INDEX)) {
        total = content_length;
    }
    if (total > max_bytes) {
        throw std::runtime_error("update response exceeds size limit");
    }
    std::vector<unsigned char> result;
    std::array<unsigned char, 65536> buffer{};
    while (true) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) {
            throw std::runtime_error("update response read failed");
        }
        if (read == 0) {
            break;
        }
        if (result.size() > max_bytes - read) {
            throw std::runtime_error("update response exceeds size limit");
        }
        result.insert(result.end(), buffer.begin(), buffer.begin() + read);
        if (on_progress) {
            on_progress(result.size(), total);
        }
    }
    return result;
}

std::vector<std::string> candidate_urls(const std::string& url) {
    std::vector<std::string> result;
    result.reserve(kMirrors.size() + 1);
    for (const auto mirror : kMirrors) {
        result.push_back(std::string(mirror) + url);
    }
    result.push_back(url);
    return result;
}

std::vector<unsigned char> request_with_fallback(
    const std::string& url,
    const std::function<void(std::uint64_t, std::uint64_t)>& on_progress = {},
    std::uint64_t max_bytes = kMaxMetadataBytes) {
    std::string last_error = "all update endpoints failed";
    for (const auto& candidate : candidate_urls(url)) {
        try {
            return request_bytes(candidate, on_progress, max_bytes);
        } catch (const std::exception& error) {
            last_error = error.what();
        }
    }
    throw std::runtime_error(last_error);
}

std::string clean_tag(const nlohmann::json& release) {
    auto value = release.value("tag_name", std::string());
    while (!value.empty() && (value.front() == 'v' || value.front() == 'V')) {
        value.erase(value.begin());
    }
    return value;
}

std::vector<std::string> split(std::string_view value, char separator) {
    std::vector<std::string> parts;
    std::size_t offset = 0;
    while (offset <= value.size()) {
        const auto end = value.find(separator, offset);
        parts.emplace_back(value.substr(
            offset, end == std::string_view::npos ? value.size() - offset
                                                  : end - offset));
        if (end == std::string_view::npos) {
            break;
        }
        offset = end + 1;
    }
    return parts;
}

bool numeric_identifier(std::string_view value) {
    return !value.empty() &&
           std::all_of(value.begin(), value.end(), [](unsigned char character) {
               return std::isdigit(character) != 0;
           });
}

bool valid_numeric_identifier(std::string_view value) {
    return numeric_identifier(value) &&
           (value.size() == 1 || value.front() != '0');
}

int compare_numeric_identifiers(std::string_view left,
                                std::string_view right) {
    if (left.size() != right.size()) {
        return left.size() < right.size() ? -1 : 1;
    }
    if (left == right) {
        return 0;
    }
    return left < right ? -1 : 1;
}

struct SemanticVersion {
    std::array<unsigned long long, 3> core{};
    std::vector<std::string> prerelease;
};

std::optional<SemanticVersion> parse_semantic_version(std::string value) {
    while (!value.empty() && (value.front() == 'v' || value.front() == 'V')) {
        value.erase(value.begin());
    }
    const auto build = value.find('+');
    if (build != std::string::npos) {
        value.resize(build);
    }
    std::string prerelease;
    const auto dash = value.find('-');
    if (dash != std::string::npos) {
        prerelease = value.substr(dash + 1);
        value.resize(dash);
        if (prerelease.empty()) {
            return std::nullopt;
        }
    }
    const auto core_parts = split(value, '.');
    if (core_parts.size() != 3) {
        return std::nullopt;
    }
    SemanticVersion result;
    try {
        for (std::size_t index = 0; index < core_parts.size(); ++index) {
            if (!valid_numeric_identifier(core_parts[index])) {
                return std::nullopt;
            }
            result.core[index] = std::stoull(core_parts[index]);
        }
    } catch (...) {
        return std::nullopt;
    }
    if (!prerelease.empty()) {
        result.prerelease = split(prerelease, '.');
        for (const auto& identifier : result.prerelease) {
            if (identifier.empty() ||
                !std::all_of(identifier.begin(), identifier.end(),
                             [](unsigned char character) {
                                 return std::isalnum(character) != 0 ||
                                        character == '-';
                             })) {
                return std::nullopt;
            }
            if (numeric_identifier(identifier) &&
                !valid_numeric_identifier(identifier)) {
                return std::nullopt;
            }
        }
    }
    return result;
}

int compare_semantic_versions(const SemanticVersion& left,
                              const SemanticVersion& right) {
    if (left.core != right.core) {
        return left.core < right.core ? -1 : 1;
    }
    if (left.prerelease.empty() != right.prerelease.empty()) {
        return left.prerelease.empty() ? 1 : -1;
    }
    for (std::size_t index = 0;
         index < left.prerelease.size() && index < right.prerelease.size();
         ++index) {
        const auto& left_part = left.prerelease[index];
        const auto& right_part = right.prerelease[index];
        if (left_part == right_part) {
            continue;
        }
        const bool left_numeric = numeric_identifier(left_part);
        const bool right_numeric = numeric_identifier(right_part);
        if (left_numeric && right_numeric) {
            return compare_numeric_identifiers(left_part, right_part);
        }
        if (left_numeric != right_numeric) {
            return left_numeric ? -1 : 1;
        }
        return left_part < right_part ? -1 : 1;
    }
    if (left.prerelease.size() == right.prerelease.size()) {
        return 0;
    }
    return left.prerelease.size() < right.prerelease.size() ? -1 : 1;
}

std::optional<std::string> parse_checksum(
    const std::vector<unsigned char>& bytes, const std::string& asset_name) {
    std::string text(bytes.begin(), bytes.end());
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::istringstream fields(line);
        std::string hash;
        std::string filename;
        fields >> hash;
        if (!is_sha256(hash)) {
            continue;
        }
        fields >> filename;
        if (!filename.empty() && filename.front() == '*') {
            filename.erase(filename.begin());
        }
        if (filename.empty() || filename == asset_name) {
            return lower_ascii(hash);
        }
    }
    return std::nullopt;
}

std::filesystem::path destination_for(const std::string& url) {
    auto name = url.substr(url.find_last_of('/') + 1);
    const auto query = name.find_first_of("?#");
    if (query != std::string::npos) {
        name.resize(query);
    }
    if (name.empty() || !name.ends_with(".exe")) {
        name = "OhMyMemeNative-update-setup.exe";
    }
    return std::filesystem::temp_directory_path() / widen(name);
}

bool launch_installer(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) {
        return false;
    }
    const auto result = reinterpret_cast<std::intptr_t>(ShellExecuteW(
        nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return result > 32;
}

}  // namespace

int compare_versions(const std::string& left, const std::string& right) {
    const auto parsed_left = parse_semantic_version(left);
    const auto parsed_right = parse_semantic_version(right);
    if (!parsed_left || !parsed_right) {
        return 0;
    }
    return compare_semantic_versions(*parsed_left, *parsed_right);
}

nlohmann::json select_release(const nlohmann::json& releases,
                              const std::string& current_version) {
    const auto current = parse_semantic_version(current_version);
    if (!current) {
        return {{"latest", ""},
                {"download_url", ""},
                {"checksum_url", ""},
                {"asset_name", ""},
                {"has_update", false},
                {"error", "invalid current version"}};
    }
    std::string best_tag;
    std::string best_url;
    std::string best_checksum_url;
    std::string best_asset_name;
    std::optional<SemanticVersion> best;
    if (releases.is_array()) {
        for (const auto& release : releases) {
            if (release.value("draft", false)) {
                continue;
            }
            const auto tag = clean_tag(release);
            const auto version = parse_semantic_version(tag);
            if (!version ||
                (current->prerelease.empty() &&
                 (release.value("prerelease", false) ||
                  !version->prerelease.empty()))) {
                continue;
            }
            const auto asset_name =
                "OhMyMemeNative-" + tag + "-setup.exe";
            const auto checksum_name = asset_name + ".sha256";
            std::string url;
            std::string checksum_url;
            if (release.contains("assets") && release.at("assets").is_array()) {
                for (const auto& asset : release.at("assets")) {
                    const auto name = asset.value("name", std::string());
                    const auto asset_url =
                        asset.value("browser_download_url", std::string());
                    if (!asset_url.starts_with(kTrustedAssetPrefix)) {
                        continue;
                    }
                    if (name == asset_name) {
                        url = asset_url;
                    } else if (name == checksum_name) {
                        checksum_url = asset_url;
                    }
                }
            }
            if (url.empty() || checksum_url.empty()) {
                continue;
            }
            if (!best || compare_semantic_versions(*version, *best) > 0) {
                best = *version;
                best_tag = tag;
                best_url = url;
                best_checksum_url = checksum_url;
                best_asset_name = asset_name;
            }
        }
    }
    return {{"latest", best_tag},
            {"download_url", best_url},
            {"checksum_url", best_checksum_url},
            {"asset_name", best_asset_name},
            {"has_update",
             best && compare_semantic_versions(*best, *current) > 0},
            {"error", best_tag.empty() ? "no compatible Native releases" : ""}};
}

bool validate_update_installer(
    const std::filesystem::path& path, const std::string& expected_sha256,
    const std::string& expected_publisher,
    const InstallerSignatureVerifier& signature_verifier) {
    if (!std::filesystem::is_regular_file(path) ||
        !is_sha256(expected_sha256) || expected_publisher.empty()) {
        return false;
    }
    if (lower_ascii(sha256_file(path)) != lower_ascii(expected_sha256)) {
        return false;
    }
    if (signature_verifier) {
        return signature_verifier(path, expected_publisher);
    }
    return verify_authenticode_publisher(path, expected_publisher);
}

UpdateService::UpdateService(UpdateSecurityPolicy policy)
    : state_({{"progress", 0},
              {"status", "idle"},
              {"error", ""},
              {"path", nullptr}}),
      policy_(std::move(policy)) {
    if (policy_.publisher.empty()) {
        policy_.publisher = std::string(product::update_publisher);
    }
    if (!policy_.validate_installer) {
        policy_.validate_installer = [](const auto& path, const auto& hash,
                                        const auto& publisher) {
            return validate_update_installer(path, hash, publisher);
        };
    }
}

UpdateService::~UpdateService() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

nlohmann::json UpdateService::check_latest(bool debug) {
    {
        std::lock_guard lock(mutex_);
        approved_download_.reset();
    }
    nlohmann::json releases;
    try {
        const auto bytes = request_with_fallback(kReleaseListUrl);
        releases = nlohmann::json::parse(bytes.begin(), bytes.end());
    } catch (...) {
        try {
            const auto bytes = request_with_fallback(kLatestUrl);
            releases = nlohmann::json::array(
                {nlohmann::json::parse(bytes.begin(), bytes.end())});
        } catch (const std::exception& error) {
            return {{"latest", ""},
                    {"download_url", ""},
                    {"has_update", false},
                    {"current", std::string(product::version)},
                    {"error", error.what()}};
        }
    }
    auto result = select_release(releases, std::string(product::version));
    result["current"] = std::string(product::version);
    if (!result.value("has_update", false) && !debug) {
        return result;
    }
    if (result.value("download_url", std::string()).empty() ||
        result.value("checksum_url", std::string()).empty()) {
        result["has_update"] = false;
        result["error"] = "Native release is missing its checksum asset";
        return result;
    }
    if (policy_.publisher.empty()) {
        result["has_update"] = false;
        result["error"] = "Native update publisher is not configured";
        return result;
    }
    try {
        const auto checksum_bytes = request_bytes(
            result.at("checksum_url").get<std::string>(), {},
            kMaxChecksumBytes);
        const auto checksum = parse_checksum(
            checksum_bytes, result.at("asset_name").get<std::string>());
        if (!checksum) {
            throw std::runtime_error("invalid Native release checksum");
        }
        {
            std::lock_guard lock(mutex_);
            approved_download_ = ApprovedDownload{
                result.at("download_url").get<std::string>(), *checksum};
        }
        result["sha256"] = *checksum;
        result["has_update"] = true;
        result["error"] = "";
    } catch (const std::exception& error) {
        result["has_update"] = false;
        result["error"] = error.what();
    }
    return result;
}

std::optional<UpdateService::ApprovedDownload>
UpdateService::approved_download(const std::string& url) const {
    std::lock_guard lock(mutex_);
    if (!approved_download_ || approved_download_->url != url) {
        return std::nullopt;
    }
    return approved_download_;
}

bool UpdateService::start_download(const std::string& url) {
    if (url.empty() || !approved_download(url)) {
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (state_.at("status") == "downloading") {
            return false;
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard lock(mutex_);
        state_ = {{"progress", 0},
                  {"status", "downloading"},
                  {"error", ""},
                  {"path", nullptr}};
    }
    worker_ = std::thread(&UpdateService::download_worker, this, url);
    return true;
}

nlohmann::json UpdateService::progress() const {
    std::lock_guard lock(mutex_);
    return state_;
}

std::filesystem::path UpdateService::download_release(const std::string& url) {
    const auto approval = approved_download(url);
    if (!approval) {
        throw std::runtime_error("Native update URL is not approved");
    }
    const auto destination = destination_for(url);
    const auto temporary = destination.wstring() + L".part";
    const auto bytes = request_with_fallback(url, {}, kMaxInstallerBytes);
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) {
        std::filesystem::remove(temporary);
        throw std::runtime_error("failed to save downloaded installer");
    }
    if (!policy_.validate_installer(temporary, approval->sha256,
                                    policy_.publisher)) {
        std::filesystem::remove(temporary);
        throw std::runtime_error(
            "Native installer hash or Authenticode publisher is invalid");
    }
    std::error_code error;
    std::filesystem::remove(destination, error);
    std::filesystem::rename(temporary, destination);
    return destination;
}

void UpdateService::download_worker(std::string url) {
    try {
        const auto approval = approved_download(url);
        if (!approval) {
            throw std::runtime_error("Native update URL is not approved");
        }
        const auto destination = destination_for(url);
        const auto temporary = destination.wstring() + L".part";
        const auto bytes = request_with_fallback(
            url, [this](std::uint64_t done, std::uint64_t total) {
                std::lock_guard lock(mutex_);
                state_["progress"] = total > 0
                                         ? std::min<std::uint64_t>(
                                               99, done * 100 / total)
                                         : 80;
            },
            kMaxInstallerBytes);
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output) {
            std::filesystem::remove(temporary);
            throw std::runtime_error("failed to save downloaded installer");
        }
        if (!policy_.validate_installer(temporary, approval->sha256,
                                        policy_.publisher)) {
            std::filesystem::remove(temporary);
            throw std::runtime_error(
                "Native installer hash or Authenticode publisher is invalid");
        }
        std::error_code error;
        std::filesystem::remove(destination, error);
        std::filesystem::rename(temporary, destination);
        std::lock_guard lock(mutex_);
        state_ = {{"progress", 100},
                  {"status", "done"},
                  {"error", ""},
                  {"path", narrow(destination.wstring())},
                  {"sha256", approval->sha256}};
    } catch (const std::exception& error) {
        std::lock_guard lock(mutex_);
        state_["status"] = "error";
        state_["error"] = error.what();
    }
}

bool UpdateService::run_downloaded_installer() {
    std::filesystem::path path;
    std::string sha256;
    {
        std::lock_guard lock(mutex_);
        if (state_.at("status") != "done" || state_.at("path").is_null() ||
            !state_.contains("sha256")) {
            return false;
        }
        path = widen(state_.at("path").get<std::string>());
        sha256 = state_.at("sha256").get<std::string>();
    }
    if (!policy_.validate_installer(path, sha256, policy_.publisher) ||
        !launch_installer(path)) {
        return false;
    }
    std::lock_guard lock(mutex_);
    state_["status"] = "idle";
    return true;
}

bool UpdateService::run_downloaded_installer(
    const std::filesystem::path& path, const std::string& url) {
    const auto approval = approved_download(url);
    return approval &&
           policy_.validate_installer(path, approval->sha256,
                                      policy_.publisher) &&
           launch_installer(path);
}

void bind_update_api(BridgeDispatcher& bridge, UpdateService& updater,
                     const std::function<void()>& request_quit) {
    bridge.bind("check_update", [&updater](const auto& args) {
        if (args.size() > 1 ||
            (!args.empty() && !args.at(0).is_boolean())) {
            throw std::invalid_argument("check_update has invalid arguments");
        }
        return updater.check_latest(!args.empty() && args.at(0).get<bool>());
    });
    bridge.bind("start_download", [&updater](const auto& args) {
        if (args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("start_download has invalid arguments");
        }
        return nlohmann::json(updater.start_download(args.at(0)));
    });
    bridge.bind("get_download_progress", [&updater](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "get_download_progress takes no arguments");
        }
        return updater.progress();
    });
    bridge.bind("run_downloaded_installer",
                [&updater, request_quit](const auto& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "run_downloaded_installer takes no arguments");
                    }
                    const bool launched = updater.run_downloaded_installer();
                    if (launched && request_quit) {
                        request_quit();
                    }
                    return nlohmann::json(launched);
                });
    bridge.bind("download_update",
                [&updater, request_quit](const auto& args) {
        if (args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("download_update has invalid arguments");
        }
        try {
            const auto path = updater.download_release(args.at(0));
            const bool launched =
                updater.run_downloaded_installer(path, args.at(0));
            if (launched && request_quit) {
                request_quit();
            }
            return nlohmann::json{
                {"ok", launched},
                {"error", launched ? "" : "run installer failed"}};
        } catch (const std::exception& error) {
            return nlohmann::json{{"ok", false}, {"error", error.what()}};
        }
                });
}

}  // namespace ohmymeme
