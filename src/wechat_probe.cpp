#include "ohmymeme/wechat_probe.h"
#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/import_service.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cstdint>
#include <sqlite3.h>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <winver.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#endif

namespace ohmymeme {
namespace {

void log_probe_summary(std::string_view operation,
                       const BridgeDispatcher::Json& result) {
    std::ostringstream message;
    message << "operation=" << operation
            << " status=" << result.value("status", std::string("unknown"))
            << " reason=" << result.value("reason", std::string(""));
    for (const auto key : {"account", "version", "pid",
                           "root_source", "root_exists", "account_directory_count",
                           "source_count", "mapped_count", "complete",
                           "regions_scanned", "memory_reads",
                           "module_base_found", "process_open_error",
                           "module_snapshot_error", "virtual_query_error",
                           "total", "imported", "duplicates", "failed",
                           "committed", "rolled_back"}) {
        if (!result.contains(key)) continue;
        if (result.at(key).is_string()) {
            message << ' ' << key << '=' << result.at(key).get<std::string>();
        } else if (result.at(key).is_boolean()) {
            message << ' ' << key << '='
                    << (result.at(key).get<bool>() ? "true" : "false");
        } else if (result.at(key).is_number()) {
            message << ' ' << key << '=' << result.at(key).dump();
        }
    }
    if (result.contains("account_path") && result.at("account_path").is_string()) {
        const auto path = result.at("account_path").get<std::string>();
        const auto separator = path.find_last_of("/\\");
        message << " account_path_redacted="
                << path.substr(separator == std::string::npos ? 0 : separator + 1);
    }
    write_diagnostic_log("wechat_probe", message.str());
}

std::string path_utf8(const std::filesystem::path& path);

constexpr std::string_view kSupportedWechatVersion = "4.1.11.55";
constexpr std::string_view kWechatHost = "vweixinf.tc.qq.com";
constexpr std::string_view kWechatPath = "/110/20401/stodownload";
constexpr std::string_view kWechatAlternatePath = "/110/20402/stodownload";
constexpr std::string_view kWechatEncryptedHost = "wxapp.tc.qq.com";
constexpr std::string_view kWechatEncryptedPath = "/262/20304/stodownload";
constexpr std::size_t kMaxWechatDownload = 20U * 1024U * 1024U;
constexpr std::size_t kScanChunkSize = 4U * 1024U * 1024U;
constexpr std::size_t kMaxScanRegion = 512U * 1024U * 1024U;
constexpr std::size_t kScanOverlap = 2048U;
constexpr std::uintptr_t kWechatCipherLiteralRva = 0x87798C8;
constexpr std::size_t kMaxCipherScanBytes = 1U * 1024U * 1024U * 1024U;
std::mutex wechat_operation_mutex;

bool is_wechat_direct_path(std::string_view path) {
    return path == kWechatPath || path == kWechatAlternatePath;
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return value;
}

bool is_md5(std::string_view value) {
    if (value.size() != 32) return false;
    return std::all_of(value.begin(), value.end(), [](char character) {
        return (character >= '0' && character <= '9') ||
               (character >= 'a' && character <= 'f') ||
               (character >= 'A' && character <= 'F');
    });
}

int hex_value(unsigned char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::optional<std::vector<unsigned char>> decode_hex(std::string_view value) {
    if (value.size() % 2 != 0) return std::nullopt;
    std::vector<unsigned char> result(value.size() / 2);
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto high = hex_value(static_cast<unsigned char>(value[index * 2]));
        const auto low =
            hex_value(static_cast<unsigned char>(value[index * 2 + 1]));
        if (high < 0 || low < 0) return std::nullopt;
        result[index] = static_cast<unsigned char>((high << 4) | low);
    }
    return result;
}

std::optional<std::string> wechat_transport_md5(std::string_view url) {
    const auto lowered = lower_ascii(std::string(url));
    const std::array<std::string, 6> prefixes = {
        "http://" + std::string(kWechatHost) + std::string(kWechatPath) + "?",
        "https://" + std::string(kWechatHost) + std::string(kWechatPath) + "?",
        "http://" + std::string(kWechatHost) +
            std::string(kWechatAlternatePath) + "?",
        "https://" + std::string(kWechatHost) +
            std::string(kWechatAlternatePath) + "?",
        "http://" + std::string(kWechatEncryptedHost) +
            std::string(kWechatEncryptedPath) + "?",
        "https://" + std::string(kWechatEncryptedHost) +
            std::string(kWechatEncryptedPath) + "?"};
    if (std::none_of(prefixes.begin(), prefixes.end(), [&](const auto& prefix) {
            return lowered.rfind(prefix, 0) == 0;
        })) {
        return std::nullopt;
    }
    const auto query = lowered.substr(lowered.find('?') + 1);
    std::size_t offset = 0;
    while (offset < query.size()) {
        const auto end = query.find('&', offset);
        const auto item = query.substr(offset, end == std::string::npos
                                                   ? std::string::npos
                                                   : end - offset);
        if (item.rfind("m=", 0) == 0 && item.size() >= 34) {
            const auto value = item.substr(2, 32);
            if (is_md5(value)) return value;
            return std::nullopt;
        }
        if (end == std::string::npos) break;
        offset = end + 1;
    }
    return std::nullopt;
}

std::optional<std::vector<unsigned char>> decrypt_aes_cbc(
    const std::vector<unsigned char>& bytes,
    const std::vector<unsigned char>& key) {
    if (bytes.empty() || bytes.size() % 16 != 0 || key.size() != 16) {
        return std::nullopt;
    }
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
        EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!context ||
        EVP_DecryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr, key.data(),
                           key.data()) != 1) {
        return std::nullopt;
    }
    std::vector<unsigned char> output(bytes.size() + 16);
    int written = 0;
    int final = 0;
    if (EVP_DecryptUpdate(context.get(), output.data(), &written, bytes.data(),
                          static_cast<int>(bytes.size())) != 1 ||
        EVP_DecryptFinal_ex(context.get(), output.data() + written, &final) != 1) {
        return std::nullopt;
    }
    output.resize(static_cast<std::size_t>(written + final));
    return output;
}

std::string md5_bytes(const std::vector<unsigned char>& bytes) {
#ifdef _WIN32
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &length, EVP_md5(),
                   nullptr) != 1 || length != 16) {
        return {};
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
#else
    return {};
#endif
}

std::string image_extension(const std::vector<unsigned char>& bytes) {
    if (bytes.size() >= 8 && bytes[0] == 0x89 && bytes[1] == 'P' &&
        bytes[2] == 'N' && bytes[3] == 'G') {
        return ".png";
    }
    if (bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 &&
        bytes[2] == 0xff) {
        return ".jpg";
    }
    if (bytes.size() >= 6 &&
        (std::memcmp(bytes.data(), "GIF87a", 6) == 0 ||
         std::memcmp(bytes.data(), "GIF89a", 6) == 0)) {
        return ".gif";
    }
    if (bytes.size() >= 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
        std::memcmp(bytes.data() + 8, "WEBP", 4) == 0) {
        return ".webp";
    }
    if (bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M') {
        return ".bmp";
    }
    return {};
}

#ifdef _WIN32
struct HandleCloser {
    void operator()(HANDLE handle) const {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;
struct HttpCloser {
    void operator()(void* handle) const {
        if (handle) WinHttpCloseHandle(reinterpret_cast<HINTERNET>(handle));
    }
};
using HttpHandle = std::unique_ptr<void, HttpCloser>;

std::wstring widen_utf8(std::string_view value) {
    if (value.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          value.data(),
                                          static_cast<int>(value.size()), nullptr,
                                          0);
    if (count <= 0) return {};
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count);
    return result;
}

std::string narrow_wide(std::wstring_view value) {
    if (value.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                          value.data(),
                                          static_cast<int>(value.size()), nullptr,
                                          0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count,
                        nullptr, nullptr);
    return result;
}

std::optional<std::wstring> file_version(const std::filesystem::path& path) {
    const auto path_text = path.wstring();
    const DWORD size = GetFileVersionInfoSizeW(path_text.c_str(), nullptr);
    if (size == 0) return std::nullopt;
    std::vector<unsigned char> bytes(size);
    if (!GetFileVersionInfoW(path_text.c_str(), 0, size, bytes.data())) {
        return std::nullopt;
    }
    VS_FIXEDFILEINFO* info = nullptr;
    UINT info_size = 0;
    if (!VerQueryValueW(bytes.data(), L"\\", reinterpret_cast<void**>(&info),
                        &info_size) || info == nullptr || info_size == 0) {
        return std::nullopt;
    }
    return std::to_wstring(HIWORD(info->dwFileVersionMS)) + L"." +
           std::to_wstring(LOWORD(info->dwFileVersionMS)) + L"." +
           std::to_wstring(HIWORD(info->dwFileVersionLS)) + L"." +
           std::to_wstring(LOWORD(info->dwFileVersionLS));
}

std::optional<std::filesystem::path> weixin_module(DWORD pid) {
    UniqueHandle snapshot(CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
    if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) return std::nullopt;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot.get(), &entry)) return std::nullopt;
    do {
        if (_wcsicmp(entry.szModule, L"Weixin.dll") == 0) {
            return std::filesystem::path(entry.szExePath);
        }
    } while (Module32NextW(snapshot.get(), &entry));
    return std::nullopt;
}

bool readable_protection(DWORD protect) {
    const auto base = protect & 0xff;
    return base == PAGE_READONLY || base == PAGE_READWRITE ||
           base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool contains_bytes(const std::vector<unsigned char>& bytes,
                    const std::vector<unsigned char>& needle) {
    if (needle.empty() || needle.size() > bytes.size()) return false;
    return std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end()) !=
           bytes.end();
}

std::optional<std::vector<unsigned char>> read_process_bytes(
    HANDLE process, std::uintptr_t address, std::size_t size) {
    if (size == 0 || size > 4096) return std::nullopt;
    std::vector<unsigned char> bytes(size);
    SIZE_T read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<const void*>(address),
                           bytes.data(), size, &read) || read != size) {
        return std::nullopt;
    }
    return bytes;
}

std::optional<WechatRawKey> find_wechat_raw_key(
    HANDLE process, std::uintptr_t module_base,
    const std::filesystem::path& database_path, std::size_t& scanned_bytes) {
    std::ifstream database(database_path, std::ios::binary);
    if (!database) return std::nullopt;
    std::array<unsigned char, 4096> first_page{};
    database.read(reinterpret_cast<char*>(first_page.data()), first_page.size());
    if (database.gcount() != static_cast<std::streamsize>(first_page.size())) {
        return std::nullopt;
    }
    const std::vector<unsigned char> database_salt(first_page.begin(),
                                                   first_page.begin() + 16);
    const auto mask = read_process_bytes(
        process, module_base + kWechatCipherLiteralRva + 0x5c8, 32);
    if (!mask) return std::nullopt;
    const auto literal = module_base + kWechatCipherLiteralRva;
    std::array<unsigned char, 16> pattern{};
    std::memcpy(pattern.data(), &literal, sizeof(literal));
    const std::uint64_t node_length = 30;
    std::memcpy(pattern.data() + 8, &node_length, sizeof(node_length));

    SYSTEM_INFO system_info{};
    GetNativeSystemInfo(&system_info);
    auto address = reinterpret_cast<std::uintptr_t>(
        system_info.lpMinimumApplicationAddress);
    const auto maximum = reinterpret_cast<std::uintptr_t>(
        system_info.lpMaximumApplicationAddress);
    const auto started = std::chrono::steady_clock::now();
    std::unordered_set<std::uintptr_t> objects;
    while (address < maximum && scanned_bytes < kMaxCipherScanBytes &&
           std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now() - started)
                   .count() < 30) {
        MEMORY_BASIC_INFORMATION memory{};
        if (VirtualQueryEx(process, reinterpret_cast<void*>(address), &memory,
                           sizeof(memory)) != sizeof(memory)) {
            break;
        }
        const auto next = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) +
                          memory.RegionSize;
        if (next <= address) break;
        if (memory.State == MEM_COMMIT && memory.Type == MEM_PRIVATE &&
            memory.RegionSize <= kMaxScanRegion &&
            readable_protection(memory.Protect) &&
            !(memory.Protect & PAGE_GUARD)) {
            for (std::size_t offset = 0; offset < memory.RegionSize &&
                                           scanned_bytes < kMaxCipherScanBytes;
                 offset += kScanChunkSize - 15) {
                const auto count =
                    (std::min)(kScanChunkSize, memory.RegionSize - offset);
                std::vector<unsigned char> buffer(count);
                SIZE_T read = 0;
                if (!ReadProcessMemory(
                        process,
                        reinterpret_cast<const void*>(
                            reinterpret_cast<std::uintptr_t>(memory.BaseAddress) +
                            offset),
                        buffer.data(), count, &read) ||
                    read == 0) {
                    continue;
                }
                scanned_bytes += read;
                buffer.resize(read);
                for (std::size_t hit = 0; hit + pattern.size() <= buffer.size();
                     ++hit) {
                    if (!std::equal(pattern.begin(), pattern.end(),
                                    buffer.begin() + hit)) {
                        continue;
                    }
                    const auto hit_address =
                        reinterpret_cast<std::uintptr_t>(memory.BaseAddress) +
                        offset + hit;
                    const auto pointer = read_process_bytes(process, hit_address + 24, 8);
                    if (!pointer) continue;
                    std::uintptr_t object = 0;
                    std::memcpy(&object, pointer->data(), sizeof(object));
                    if (object == 0 || !objects.insert(object).second) continue;
                    const auto raw_meta = read_process_bytes(process, object + 0x88, 24);
                    if (!raw_meta) continue;
                    std::uintptr_t raw_buffer = 0;
                    std::uint64_t raw_length = 0;
                    std::memcpy(&raw_buffer, raw_meta->data() + 8, 8);
                    std::memcpy(&raw_length, raw_meta->data() + 16, 8);
                    if (raw_buffer == 0 || raw_length != 99) continue;
                    const auto encoded = read_process_bytes(process, raw_buffer, 99);
                    if (!encoded) continue;
                    std::vector<unsigned char> decoded(99);
                    for (std::size_t index = 0; index < decoded.size(); ++index) {
                        decoded[index] = (*encoded)[index] ^ (*mask)[index & 31];
                    }
                    const auto candidate = decode_wechat_raw_key(decoded, {});
                    if (!candidate || candidate->salt != database_salt) continue;
                    std::array<unsigned char, 16> mac_salt{};
                    for (std::size_t index = 0; index < mac_salt.size(); ++index) {
                        mac_salt[index] = first_page[index] ^ 0x3a;
                    }
                    std::array<unsigned char, 32> mac_key{};
                    if (PKCS5_PBKDF2_HMAC(
                            reinterpret_cast<const char*>(candidate->key.data()),
                            static_cast<int>(candidate->key.size()), mac_salt.data(),
                            static_cast<int>(mac_salt.size()), 2, EVP_sha512(),
                            static_cast<int>(mac_key.size()), mac_key.data()) != 1) {
                        continue;
                    }
                    std::array<unsigned char, 4020> input{};
                    std::memcpy(input.data(), first_page.data() + 16, 4016);
                    input[4016] = 1;
                    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
                    unsigned int digest_length = 0;
                    if (HMAC(EVP_sha512(), mac_key.data(),
                             static_cast<int>(mac_key.size()),
                             input.data(), static_cast<int>(input.size()), digest.data(),
                             &digest_length) != nullptr &&
                        digest_length == 64 &&
                        std::equal(digest.begin(), digest.begin() + 64,
                                   first_page.end() - 64)) {
                        return candidate;
                    }
                }
            }
        }
        address = next;
    }
    return std::nullopt;
}

BridgeDispatcher::Json query_decrypted_wechat_database(
    const std::filesystem::path& database_path,
    const std::vector<unsigned char>& key) {
    BridgeDispatcher::Json result{{"status", "resource_unmapped"},
                                  {"reason", "database_query_failed"},
                                  {"files", BridgeDispatcher::Json::array()},
                                  {"read_only", true},
                                  {"wal_present", false},
                                  {"wal_frames", 0},
                                  {"wal_applied", 0}};
    std::ifstream input(database_path, std::ios::binary);
    if (!input) {
        result["reason"] = "database_open_failed";
        return result;
    }
    input.seekg(0, std::ios::end);
    const auto length = input.tellg();
    if (length <= 0 || length % 4096 != 0 || key.size() != 32) {
        result["reason"] = "database_layout_invalid";
        return result;
    }
    input.seekg(0, std::ios::beg);
    const auto temporary = std::filesystem::temp_directory_path() /
                           (L"OhMyMemeWechat-" + std::to_wstring(GetTickCount64()) +
                            L".db");
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
        result["reason"] = "temporary_database_open_failed";
        return result;
    }
    const auto page_count = static_cast<std::size_t>(length / 4096);
    std::array<unsigned char, 16> iv{};
    for (std::size_t page = 1; page <= page_count; ++page) {
        std::array<unsigned char, 4096> encrypted{};
        input.read(reinterpret_cast<char*>(encrypted.data()), encrypted.size());
        if (input.gcount() != static_cast<std::streamsize>(encrypted.size())) {
            output.close();
            std::error_code error;
            std::filesystem::remove(temporary, error);
            result["reason"] = "database_read_failed";
            return result;
        }
        const auto encrypted_offset = page == 1 ? 16U : 0U;
        const auto encrypted_size = 4096U - 80U - encrypted_offset;
        std::memcpy(iv.data(), encrypted.data() + 4096 - 80, iv.size());
        std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
            EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
        if (!context || EVP_DecryptInit_ex(context.get(), EVP_aes_256_cbc(),
                                           nullptr, key.data(), iv.data()) != 1) {
            output.close();
            std::error_code error;
            std::filesystem::remove(temporary, error);
            result["reason"] = "database_decrypt_init_failed";
            return result;
        }
        std::vector<unsigned char> plain(encrypted_size + 16);
        int written = 0;
        int final = 0;
        EVP_CIPHER_CTX_set_padding(context.get(), 0);
        if (EVP_DecryptUpdate(context.get(), plain.data(), &written,
                              encrypted.data() + encrypted_offset,
                              encrypted_size) != 1 ||
            EVP_DecryptFinal_ex(context.get(), plain.data() + written, &final) !=
                1) {
            output.close();
            std::error_code error;
            std::filesystem::remove(temporary, error);
            result["reason"] = "database_decrypt_failed";
            return result;
        }
        std::array<unsigned char, 4096> decrypted{};
        if (page == 1) {
            constexpr char header[] = "SQLite format 3\0";
            std::memcpy(decrypted.data(), header, sizeof(header) - 1);
            std::memcpy(decrypted.data() + 16, plain.data(), encrypted_size);
        } else {
            std::memcpy(decrypted.data(), plain.data(), encrypted_size);
        }
        output.write(reinterpret_cast<const char*>(decrypted.data()), decrypted.size());
    }
    output.close();

    const auto wal_path = database_path.string() + "-wal";
    std::ifstream wal(wal_path, std::ios::binary);
    result["wal_present"] = wal.good();
    std::size_t wal_frames = 0;
    std::size_t wal_applied = 0;
    if (wal) {
        std::array<unsigned char, 32> wal_header{};
        wal.read(reinterpret_cast<char*>(wal_header.data()), wal_header.size());
        if (wal.gcount() == static_cast<std::streamsize>(wal_header.size())) {
            std::fstream merged(temporary, std::ios::binary | std::ios::in |
                                             std::ios::out);
            std::array<unsigned char, 24> frame_header{};
            std::array<unsigned char, 4096> encrypted_page{};
            while (wal.read(reinterpret_cast<char*>(frame_header.data()),
                            frame_header.size())) {
                if (!wal.read(reinterpret_cast<char*>(encrypted_page.data()),
                              encrypted_page.size())) {
                    break;
                }
                ++wal_frames;
                const auto page_number =
                    (static_cast<std::uint32_t>(frame_header[0]) << 24U) |
                    (static_cast<std::uint32_t>(frame_header[1]) << 16U) |
                    (static_cast<std::uint32_t>(frame_header[2]) << 8U) |
                    static_cast<std::uint32_t>(frame_header[3]);
                if (!merged || page_number == 0) continue;
                const auto encrypted_offset = page_number == 1 ? 16U : 0U;
                const auto encrypted_size = 4096U - 80U - encrypted_offset;
                std::memcpy(iv.data(), encrypted_page.data() + 4096 - 80,
                            iv.size());
                std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>
                    context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
                if (!context || EVP_DecryptInit_ex(context.get(), EVP_aes_256_cbc(),
                                                   nullptr, key.data(), iv.data()) != 1) {
                    continue;
                }
                std::vector<unsigned char> plain(encrypted_size + 16);
                int written = 0;
                int final = 0;
                EVP_CIPHER_CTX_set_padding(context.get(), 0);
                if (EVP_DecryptUpdate(context.get(), plain.data(), &written,
                                      encrypted_page.data() + encrypted_offset,
                                      encrypted_size) != 1 ||
                    EVP_DecryptFinal_ex(context.get(), plain.data() + written,
                                        &final) != 1) {
                    continue;
                }
                std::array<unsigned char, 4096> decrypted{};
                if (page_number == 1) {
                    constexpr char header[] = "SQLite format 3\0";
                    std::memcpy(decrypted.data(), header, sizeof(header) - 1);
                    std::memcpy(decrypted.data() + 16, plain.data(), encrypted_size);
                } else {
                    std::memcpy(decrypted.data(), plain.data(), encrypted_size);
                }
                const auto offset = (static_cast<std::uint64_t>(page_number) - 1U) *
                                    4096U;
                merged.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
                merged.write(reinterpret_cast<const char*>(decrypted.data()),
                             decrypted.size());
                if (merged) ++wal_applied;
            }
        }
    }
    result["wal_frames"] = wal_frames;
    result["wal_applied"] = wal_applied;
    sqlite3* connection = nullptr;
    if (sqlite3_open_v2(temporary.string().c_str(), &connection,
                        SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (connection) sqlite3_close(connection);
        std::error_code error;
        std::filesystem::remove(temporary, error);
        result["reason"] = "sqlite_open_failed";
        return result;
    }
    sqlite3_stmt* statement = nullptr;
    const char* sql =
        "SELECT type,md5,aes_key,cdn_url,encrypt_url,extern_url,extern_md5 "
        "FROM kNonStoreEmoticonTable ORDER BY rowid ASC";
    if (sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr) != SQLITE_OK) {
        sqlite3_close(connection);
        std::error_code error;
        std::filesystem::remove(temporary, error);
        result["reason"] = "sqlite_prepare_failed";
        return result;
    }
    struct Metadata {
        int type = 0;
        std::string aes_key;
        std::string url;
    };
    std::unordered_map<std::string, Metadata> metadata;
    std::vector<std::pair<int, std::string>> indexed_rows;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const auto type = sqlite3_column_int(statement, 0);
        const auto text = [&](int column) {
            const auto* value = sqlite3_column_text(statement, column);
            return value ? std::string(reinterpret_cast<const char*>(value)) : std::string();
        };
        const auto md5 = text(1);
        auto url = text(4);
        if (url.empty()) url = text(3);
        if (url.empty()) url = text(5);
        const auto aes = text(2);
        if (is_md5(md5)) {
            const auto normalized = lower_ascii(md5);
            metadata[normalized] = {type, aes, url};
            indexed_rows.emplace_back(type, normalized);
        }
    }
    sqlite3_finalize(statement);
    std::vector<std::string> favorite_order;
    sqlite3_stmt* favorite_statement = nullptr;
    if (sqlite3_prepare_v2(
            connection,
            "SELECT md5 FROM kFavEmoticonOrderTable ORDER BY rowid ASC", -1,
            &favorite_statement, nullptr) == SQLITE_OK) {
        while (sqlite3_step(favorite_statement) == SQLITE_ROW) {
            const auto* value = sqlite3_column_text(favorite_statement, 0);
            if (!value) continue;
            const auto md5 = lower_ascii(
                std::string(reinterpret_cast<const char*>(value)));
            if (is_md5(md5)) favorite_order.push_back(md5);
        }
        sqlite3_finalize(favorite_statement);
    }
    favorite_order = select_wechat_sticker_order(favorite_order, indexed_rows);
    sqlite3_close(connection);
    std::error_code error;
    std::filesystem::remove(temporary, error);
    for (const auto& md5 : favorite_order) {
        const auto found = metadata.find(md5);
        if (found == metadata.end() || found->second.url.empty()) continue;
        result["files"].push_back({{"md5", md5},
                                    {"url", found->second.url},
                                    {"aes_key", found->second.aes_key}});
    }
    const auto source_count = favorite_order.size();
    result["source_count"] = source_count;
    result["mapped_count"] = result["files"].size();
    result["complete"] = source_count > 0 && source_count == result["files"].size();
    result["status"] = result["complete"] ? "supported" : "resource_unmapped";
    result["reason"] = result["complete"] ? "runtime_database" : "runtime_database_incomplete";
    return result;
}

std::vector<unsigned char> bytes_of(std::string_view value) {
    return {value.begin(), value.end()};
}

std::vector<unsigned char> bytes_of_wide(std::wstring_view value) {
    const auto* begin = reinterpret_cast<const unsigned char*>(value.data());
    return {begin, begin + value.size() * sizeof(wchar_t)};
}

struct RuntimeScanResult {
    BridgeDispatcher::Json snapshot;
    bool account_seen = false;
    std::string version;
    DWORD pid = 0;
    std::size_t regions = 0;
    std::size_t reads = 0;
    std::size_t marker_chunks = 0;
    std::size_t query_chunks = 0;
    std::size_t url_chunks = 0;
    DWORD process_open_error = 0;
    DWORD module_snapshot_error = 0;
    DWORD virtual_query_error = 0;
    std::size_t raw_key_scanned_bytes = 0;
    bool module_base_found = false;
};

RuntimeScanResult scan_wechat_process(const std::filesystem::path& account_root) {
    RuntimeScanResult result;
    const auto root_utf8 = path_utf8(account_root);
    const auto root_wide = account_root.wstring();
    const auto utf8_needle = bytes_of(root_utf8);
    const auto wide_needle = bytes_of_wide(root_wide);
    bool saw_process = false;
    bool saw_supported_version = false;
    bool database_snapshot_available = false;
    std::vector<std::string> snapshots;

    UniqueHandle process_snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!process_snapshot || process_snapshot.get() == INVALID_HANDLE_VALUE) {
        result.snapshot = {{"status", "resource_unmapped"},
                           {"reason", "process_enumeration_failed"},
                           {"files", BridgeDispatcher::Json::array()},
                           {"read_only", true}};
        return result;
    }
    PROCESSENTRY32W process_entry{};
    process_entry.dwSize = sizeof(process_entry);
    if (!Process32FirstW(process_snapshot.get(), &process_entry)) {
        result.snapshot = {{"status", "resource_unmapped"},
                           {"reason", "wechat_not_running"},
                           {"files", BridgeDispatcher::Json::array()},
                           {"read_only", true}};
        return result;
    }
    do {
        if (_wcsicmp(process_entry.szExeFile, L"Weixin.exe") != 0) continue;
        saw_process = true;
        const auto module = weixin_module(process_entry.th32ProcessID);
        if (!module) continue;
        const auto version = file_version(*module);
        if (!version) {
            continue;
        }
        const auto version_text = narrow_wide(*version);
        if (!wechat_runtime_generic_scan_supported(version_text)) continue;
        saw_supported_version = true;
        UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION |
                                              PROCESS_VM_READ,
                                          FALSE, process_entry.th32ProcessID));
        if (!process) {
            result.process_open_error = GetLastError();
            continue;
        }
        std::uintptr_t module_base = 0;
        UniqueHandle module_snapshot(CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
            process_entry.th32ProcessID));
        if (!module_snapshot || module_snapshot.get() == INVALID_HANDLE_VALUE) {
            result.module_snapshot_error = GetLastError();
        }
        if (module_snapshot && module_snapshot.get() != INVALID_HANDLE_VALUE) {
            MODULEENTRY32W module_entry{};
            module_entry.dwSize = sizeof(module_entry);
            if (Module32FirstW(module_snapshot.get(), &module_entry)) {
                do {
                    if (_wcsicmp(module_entry.szModule, L"Weixin.dll") == 0) {
                        module_base = reinterpret_cast<std::uintptr_t>(
                            module_entry.modBaseAddr);
                        result.module_base_found = true;
                        break;
                    }
                } while (Module32NextW(module_snapshot.get(), &module_entry));
            }
        }
        if (module_base != 0 &&
            wechat_runtime_version_supported(version_text)) {
            const auto database_path =
                account_root / L"db_storage" / L"emoticon" / L"emoticon.db";
            std::size_t cipher_scanned = 0;
            const auto raw_key = find_wechat_raw_key(
                process.get(), module_base, database_path, cipher_scanned);
            result.raw_key_scanned_bytes = cipher_scanned;
            if (raw_key) {
                result.account_seen = true;
                result.version = version_text;
                result.pid = process_entry.th32ProcessID;
                result.snapshot = query_decrypted_wechat_database(
                    database_path, raw_key->key);
                database_snapshot_available = true;
                result.snapshot["raw_key_scanned_bytes"] = cipher_scanned;
            }
        }
        SYSTEM_INFO system_info{};
        GetNativeSystemInfo(&system_info);
        auto address = reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
        const auto maximum = reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
        std::string aggregate;
        std::vector<unsigned char> tail;
        while (address < maximum) {
            MEMORY_BASIC_INFORMATION memory{};
            if (VirtualQueryEx(process.get(), reinterpret_cast<void*>(address),
                               &memory, sizeof(memory)) != sizeof(memory)) {
                result.virtual_query_error = GetLastError();
                break;
            }
            const auto next = reinterpret_cast<std::uintptr_t>(memory.BaseAddress) +
                              memory.RegionSize;
            if (next <= address) break;
            if (memory.State == MEM_COMMIT && memory.RegionSize <= kMaxScanRegion &&
                readable_protection(memory.Protect) &&
                !(memory.Protect & PAGE_GUARD)) {
                ++result.regions;
                for (std::size_t offset = 0; offset < memory.RegionSize;
                     offset += kScanChunkSize) {
                    const auto count = (std::min)(kScanChunkSize,
                                                  memory.RegionSize - offset);
                    std::vector<unsigned char> buffer(count);
                    SIZE_T read = 0;
                    if (!ReadProcessMemory(
                            process.get(),
                            reinterpret_cast<const void*>(
                                reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + offset),
                            buffer.data(), count, &read) || read == 0) {
                        continue;
                    }
                    ++result.reads;
                    buffer.resize(read);
                    std::vector<unsigned char> searchable;
                    searchable.reserve(tail.size() + buffer.size());
                    searchable.insert(searchable.end(), tail.begin(), tail.end());
                    searchable.insert(searchable.end(), buffer.begin(), buffer.end());
                    if (contains_bytes(searchable, utf8_needle) ||
                        contains_bytes(searchable, wide_needle)) {
                        result.account_seen = true;
                        result.version = version_text;
                        result.pid = process_entry.th32ProcessID;
                    }
                    const std::string chunk(searchable.begin(), searchable.end());
                    const bool has_table =
                        chunk.find("kNonStoreEmoticonTable") != std::string::npos;
                    const bool has_query =
                        chunk.find("md5 IN(") != std::string::npos ||
                        chunk.find("md5 IN (") != std::string::npos;
                    const bool has_url =
                        (chunk.find("vweixinf.tc.qq.com/110/20401/stodownload?") !=
                             std::string::npos ||
                         chunk.find("vweixinf.tc.qq.com/110/20402/stodownload?") !=
                             std::string::npos);
                    if (has_table || has_query || has_url) {
                        ++result.marker_chunks;
                        if (has_query) ++result.query_chunks;
                        if (has_url) ++result.url_chunks;
                        aggregate.append(chunk);
                        aggregate.push_back('\n');
                    }
                    if (searchable.size() > kScanOverlap) {
                        tail.assign(searchable.end() - kScanOverlap, searchable.end());
                    } else {
                        tail = searchable;
                    }
                }
            }
            address = next;
        }
        if (!aggregate.empty()) snapshots.push_back(std::move(aggregate));
        if (result.account_seen && !snapshots.empty()) break;
    } while (Process32NextW(process_snapshot.get(), &process_entry));

    std::string combined;
    for (const auto& snapshot : snapshots) combined += snapshot;
    if (!combined.empty()) {
        const auto runtime_snapshot = filter_wechat_runtime_snapshot_to_persist(
            parse_wechat_runtime_snapshot(combined), account_root,
            result.account_seen,
            wechat_runtime_version_supported(result.version));
        if (database_snapshot_available) {
            result.snapshot = merge_wechat_sticker_snapshots(
                result.snapshot, runtime_snapshot);
        } else {
            result.snapshot = runtime_snapshot;
        }
    } else if (!database_snapshot_available) {
        result.snapshot = {{"status", "resource_unmapped"},
                           {"reason", !saw_process ? "wechat_not_running"
                                                     : !saw_supported_version
                                                           ? "version_unsupported"
                                                           : result.account_seen
                                                                 ? "runtime_mapping_unavailable"
                                                                 : "account_process_not_found"},
                           {"files", BridgeDispatcher::Json::array()},
                           {"read_only", true}};
    }
    if (!saw_process) result.snapshot["reason"] = "wechat_not_running";
    else if (!saw_supported_version) result.snapshot["reason"] = "version_unsupported";
    result.snapshot["pid"] = result.pid;
    result.snapshot["version"] = result.version;
    result.snapshot["account_seen"] = result.account_seen;
    result.snapshot["regions_scanned"] = result.regions;
    result.snapshot["memory_reads"] = result.reads;
    result.snapshot["marker_chunks"] = result.marker_chunks;
    result.snapshot["query_chunks"] = result.query_chunks;
    result.snapshot["url_chunks"] = result.url_chunks;
    result.snapshot["module_base_found"] = result.module_base_found;
    result.snapshot["process_open_error"] = result.process_open_error;
    result.snapshot["module_snapshot_error"] = result.module_snapshot_error;
    result.snapshot["virtual_query_error"] = result.virtual_query_error;
    result.snapshot["raw_key_scanned_bytes"] = result.raw_key_scanned_bytes;
    return result;
}
#endif

std::filesystem::path default_root() {
#ifdef _WIN32
    std::array<wchar_t, 32768> profile{};
    const auto length = GetEnvironmentVariableW(
        L"USERPROFILE", profile.data(), static_cast<DWORD>(profile.size()));
    if (length > 0 && length < profile.size()) {
        const auto profile_path = std::filesystem::path(profile.data());
        const auto candidates = {
            profile_path / L"Documents" / L"xwechat_files",
            profile_path / L"Documents" / L"WeChat Files",
        };
        for (const auto& candidate : candidates) {
            if (std::filesystem::is_directory(candidate)) return candidate;
        }
        return profile_path / L"Documents" / L"xwechat_files";
    }
    return {};
#else
    char* profile = nullptr;
    size_t length = 0;
    if (_dupenv_s(&profile, &length, "USERPROFILE") == 0 && profile != nullptr) {
        const auto profile_path = std::filesystem::path(profile);
        const auto candidates = {
            profile_path / L"Documents" / L"xwechat_files",
            profile_path / L"Documents" / L"WeChat Files",
        };
        for (const auto& candidate : candidates) {
            if (std::filesystem::is_directory(candidate)) {
                free(profile);
                return candidate;
            }
        }
        const auto result = profile_path / L"Documents" / L"xwechat_files";
        free(profile);
        return result;
    }
    free(profile);
    return {};
#endif
}

std::string path_utf8(const std::filesystem::path& path) {
    const auto value = path.u8string();
    return {value.begin(), value.end()};
}

std::array<unsigned char, 16> shared_file_prefix(
    const std::filesystem::path& path, size_t& bytes_read) {
    std::array<unsigned char, 16> bytes{};
    bytes_read = 0;
#ifdef _WIN32
    const HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return bytes;
    }
    DWORD count = 0;
    if (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count,
                 nullptr)) {
        bytes_read = count;
    }
    CloseHandle(file);
#else
    std::ifstream input(path, std::ios::binary);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    bytes_read = static_cast<size_t>(input.gcount());
#endif
    return bytes;
}

bool sqlite_header(const std::filesystem::path& path) {
    size_t bytes_read = 0;
    const auto bytes = shared_file_prefix(path, bytes_read);
    constexpr char header[] = "SQLite format 3";
    return bytes_read >= sizeof(header) - 1 &&
           std::memcmp(bytes.data(), header, sizeof(header) - 1) == 0;
}

BridgeDispatcher::Json inspect_account(
    const std::filesystem::path& account_root) {
    BridgeDispatcher::Json result{
        {"id", path_utf8(account_root.filename())},
        {"path", path_utf8(account_root)},
        {"status", "resource_unmapped"},
        {"reason", "sticker_index_missing"},
        {"read_only", true}};
    const auto emoticon =
        account_root / L"db_storage" / L"emoticon" / L"emoticon.db";
    const auto favorite =
        account_root / L"db_storage" / L"favorite" / L"favorite.db";
    const bool has_emoticon = std::filesystem::is_regular_file(emoticon);
    const bool has_favorite = std::filesystem::is_regular_file(favorite);
    if (!has_emoticon && !has_favorite) {
        return result;
    }
    if ((has_emoticon && !sqlite_header(emoticon)) ||
        (has_favorite && !sqlite_header(favorite))) {
        result["status"] = "encrypted_index";
        result["reason"] = "wechat_index_encrypted";
        return result;
    }
    result["reason"] = "plaintext_index_mapping_unavailable";
    return result;
}

std::string file_signature(const std::filesystem::path& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    const auto stamp = std::filesystem::last_write_time(path, error)
                           .time_since_epoch()
                           .count();
    const auto utf8 = path.u8string();
    const std::string path_text(utf8.begin(), utf8.end());
    return path_text + "|" + std::to_string(size) + "|" +
           std::to_string(stamp);
}

std::filesystem::path sync_manifest_path(
    const std::filesystem::path& cache_directory) {
    return cache_directory / L".wechat-sticker-sync.json";
}

std::wstring staging_suffix() {
    return std::to_wstring(std::chrono::steady_clock::now()
                               .time_since_epoch()
                               .count());
}

}  // namespace

bool apply_wechat_wal_page(std::vector<unsigned char>& database_bytes,
                           std::uint32_t page_number,
                           std::span<const unsigned char> page_bytes) {
    if (page_number == 0 || page_bytes.size() != 4096) return false;
    const auto offset = (static_cast<std::size_t>(page_number) - 1U) * 4096U;
    if (offset > (std::numeric_limits<std::size_t>::max)() - page_bytes.size()) {
        return false;
    }
    if (database_bytes.size() < offset + page_bytes.size()) {
        database_bytes.resize(offset + page_bytes.size(), 0);
    }
    std::copy(page_bytes.begin(), page_bytes.end(), database_bytes.begin() + offset);
    return true;
}

std::vector<std::string> select_wechat_sticker_order(
    const std::vector<std::string>& favorite_order,
    const std::vector<std::pair<int, std::string>>& indexed_rows) {
    std::vector<std::string> selected;
    std::set<std::string> seen;
    const auto append = [&](const std::string& value) {
        const auto normalized = lower_ascii(value);
        if (is_md5(normalized) && seen.insert(normalized).second) {
            selected.push_back(normalized);
        }
    };
    if (!favorite_order.empty()) {
        for (const auto& md5 : favorite_order) append(md5);
        return selected;
    }
    for (const auto& [type, md5] : indexed_rows) {
        if (type == 3) append(md5);
    }
    return selected;
}

BridgeDispatcher::Json merge_wechat_sticker_snapshots(
    const BridgeDispatcher::Json& database_snapshot,
    const BridgeDispatcher::Json& runtime_snapshot) {
    auto merged = database_snapshot;
    if (!merged.contains("files") || !merged["files"].is_array()) {
        merged["files"] = BridgeDispatcher::Json::array();
    }
    std::set<std::string> known;
    for (const auto& file : merged["files"]) {
        const auto md5 = lower_ascii(file.value("md5", std::string()));
        if (is_md5(md5)) known.insert(md5);
    }
    if (runtime_snapshot.contains("files") &&
        runtime_snapshot["files"].is_array()) {
        for (const auto& file : runtime_snapshot["files"]) {
            const auto md5 = lower_ascii(file.value("md5", std::string()));
            if (!is_md5(md5) || !known.insert(md5).second) continue;
            auto copy = file;
            copy["md5"] = md5;
            merged["files"].push_back(std::move(copy));
        }
    }
    const auto database_count = merged.value("source_count", 0U);
    const auto runtime_count = runtime_snapshot.value("source_count", 0U);
    merged["source_count"] = (std::max)(database_count, runtime_count);
    merged["mapped_count"] = merged["files"].size();
    merged["complete"] = merged["source_count"] > 0 &&
                          merged["source_count"] == merged["mapped_count"];
    merged["status"] = merged["files"].empty() ? "resource_unmapped" : "supported";
    if (merged["files"].size() > database_snapshot.value("mapped_count", 0U)) {
        merged["reason"] = "runtime_database_with_runtime_mapping";
    }
    return merged;
}

std::optional<WechatRawKey> decode_wechat_raw_key(
    const std::vector<unsigned char>& encoded,
    const std::vector<unsigned char>& mask) {
    if (encoded.size() != 99 || (!mask.empty() && mask.size() != 32)) {
        return std::nullopt;
    }
    std::string decoded(encoded.size(), '\0');
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        decoded[index] = static_cast<char>(
            mask.empty() ? encoded[index]
                         : encoded[index] ^ mask[index % mask.size()]);
    }
    if (!decoded.starts_with("x'") || !decoded.ends_with("'") ||
        decoded.size() != 99) {
        return std::nullopt;
    }
    const auto key = decode_hex(std::string_view(decoded).substr(2, 64));
    const auto salt = decode_hex(std::string_view(decoded).substr(66, 32));
    if (!key || !salt || key->size() != 32 || salt->size() != 16) {
        return std::nullopt;
    }
    return WechatRawKey{*key, *salt};
}

std::optional<std::vector<unsigned char>> decode_wechat_sticker_resource(
    std::string_view expected_md5, std::string_view url,
    std::string_view aes_key, const std::vector<unsigned char>& bytes) {
    if (!is_md5(expected_md5) || bytes.empty() ||
        bytes.size() > kMaxWechatDownload) {
        return std::nullopt;
    }
    const auto transport_md5 = wechat_transport_md5(url);
    if (!transport_md5 || md5_bytes(bytes) != *transport_md5) {
        return std::nullopt;
    }
    std::vector<unsigned char> prepared = bytes;
    if (aes_key.empty()) {
        if (lower_ascii(std::string(expected_md5)) != *transport_md5) {
            return std::nullopt;
        }
    } else {
        const auto key = decode_hex(aes_key);
        if (!key || key->size() != 16) return std::nullopt;
        const auto decrypted = decrypt_aes_cbc(bytes, *key);
        if (!decrypted) return std::nullopt;
        prepared = *decrypted;
    }
    if (lower_ascii(md5_bytes(prepared)) !=
            lower_ascii(std::string(expected_md5)) ||
        image_extension(prepared).empty()) {
        return std::nullopt;
    }
    return prepared;
}

std::optional<std::vector<unsigned char>> fetch_wechat_sticker_with_retry(
    std::string_view expected_md5, std::string_view url,
    std::string_view aes_key, const WechatDownloadCallback& download,
    std::size_t max_attempts, std::chrono::milliseconds retry_delay) {
    const auto attempts = (std::max)(std::size_t{1}, max_attempts);
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        try {
            const auto decoded = decode_wechat_sticker_resource(
                expected_md5, url, aes_key, download(url));
            if (decoded) return decoded;
        } catch (...) {
        }
        if (attempt + 1 < attempts && retry_delay.count() > 0) {
            std::this_thread::sleep_for(retry_delay);
        }
    }
    return std::nullopt;
}

BridgeDispatcher::Json parse_wechat_runtime_snapshot(
    std::string_view snapshot) {
    constexpr std::string_view table_marker = "kNonStoreEmoticonTable";
    constexpr std::array<std::string_view, 5> url_prefixes = {
        "http://vweixinf.tc.qq.com/110/20401/stodownload?",
        "https://vweixinf.tc.qq.com/110/20401/stodownload?",
        "http://vweixinf.tc.qq.com/110/20402/stodownload?",
        "https://vweixinf.tc.qq.com/110/20402/stodownload?",
        "http://wxapp.tc.qq.com/262/20304/stodownload?"};
    const auto is_hex = [](char value) {
        return (value >= '0' && value <= '9') ||
               (value >= 'a' && value <= 'f') ||
               (value >= 'A' && value <= 'F');
    };
    const auto lower = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char character) {
                           return static_cast<char>(std::tolower(character));
                       });
        return value;
    };

    std::vector<std::string> ordered;
    std::set<std::string> candidates;
    std::size_t search = 0;
    while (search < snapshot.size()) {
        auto marker = snapshot.find("md5 IN(", search);
        std::size_t marker_size = 7;
        if (marker == std::string_view::npos) {
            marker = snapshot.find("md5 IN (", search);
            marker_size = 8;
        }
        if (marker == std::string_view::npos) break;
        const auto context_begin = marker > 16384 ? marker - 16384 : 0;
        const auto context = snapshot.substr(context_begin, marker - context_begin);
        const bool table_query = context.rfind(table_marker) != std::string_view::npos;
        const bool runtime_query =
            context.rfind("extern_md5") != std::string_view::npos &&
            context.rfind("encrypt_url") != std::string_view::npos &&
            context.rfind("type == 3") != std::string_view::npos;
        if (!table_query && !runtime_query) {
            search = marker + marker_size;
            continue;
        }
        const auto begin = marker + marker_size;
        auto end = snapshot.find(") ORDER BY", begin);
        if (end == std::string_view::npos || end - begin >= 16384) {
            end = snapshot.find(")ORDER BY", begin);
        }
        if (end == std::string_view::npos || end - begin >= 16384) {
            search = begin;
            continue;
        }
        const auto values = snapshot.substr(begin, end - begin);
        for (std::size_t index = 0; index + 32 <= values.size(); ++index) {
            const auto candidate = values.substr(index, 32);
            if (std::all_of(candidate.begin(), candidate.end(), is_hex)) {
                const auto normalized = lower(std::string(candidate));
                if (candidates.insert(normalized).second) {
                    ordered.push_back(normalized);
                }
                index += 31;
            }
        }
        search = end + 1;
    }

    std::unordered_map<std::string, std::string> urls;
    search = 0;
    while (search < snapshot.size()) {
        std::size_t found_prefix = std::string_view::npos;
        for (const auto prefix : url_prefixes) {
            const auto candidate = snapshot.find(prefix, search);
            if (candidate != std::string_view::npos &&
                (found_prefix == std::string_view::npos ||
                 candidate < found_prefix)) {
                found_prefix = candidate;
            }
        }
        if (found_prefix == std::string_view::npos) break;
        search = found_prefix;
        auto end = search;
        while (end < snapshot.size() && end - search < 1800) {
            const auto character = static_cast<unsigned char>(snapshot[end]);
            if (character < 33 || character > 126 || character == '"' ||
                character == '\'' || character == '<' || character == '>') {
                break;
            }
            ++end;
        }
        const auto url = std::string(snapshot.substr(search, end - search));
        const auto marker = url.find("m=");
        if (marker != std::string::npos && marker + 34 <= url.size()) {
            const auto md5 = url.substr(marker + 2, 32);
            if (std::all_of(md5.begin(), md5.end(), is_hex)) {
                const auto normalized = lower(md5);
                urls.emplace(normalized, url);
                if (url.find("filekey=") != std::string::npos &&
                    (url.find("bizid=1022") != std::string::npos ||
                     url.find("bizid=1023") != std::string::npos) &&
                    candidates.insert(normalized).second) {
                    ordered.push_back(normalized);
                }
            }
        }
        search = (std::max)(end, search + 1);
    }

    BridgeDispatcher::Json files = BridgeDispatcher::Json::array();
    for (const auto& md5 : ordered) {
        const auto found = urls.find(md5);
        if (found != urls.end()) {
            files.push_back({{"md5", md5}, {"url", found->second}});
        }
    }
    const bool complete = !ordered.empty() && files.size() == ordered.size();
    return {{"status", files.empty() ? "resource_unmapped" : "supported"},
            {"reason", files.empty() ? "runtime_mapping_unavailable"
                                      : complete ? "runtime_mapping_complete"
                                                 : "runtime_mapping_partial"},
            {"read_only", true},
            {"source_count", ordered.size()},
            {"mapped_count", files.size()},
            {"complete", complete},
            {"files", std::move(files)}};
}

BridgeDispatcher::Json reconcile_wechat_runtime_mapping(
    const BridgeDispatcher::Json& runtime_snapshot,
    const std::vector<std::string>& persist_md5s, bool account_matched,
    bool persist_accessible, bool completeness_proven) {
    auto filtered = runtime_snapshot;
    std::set<std::string> cached;
    for (const auto& value : persist_md5s) {
        const auto md5 = lower_ascii(value);
        if (is_md5(md5)) cached.insert(md5);
    }
    BridgeDispatcher::Json files = BridgeDispatcher::Json::array();
    const auto runtime_source_count = runtime_snapshot.value(
        "source_count",
        runtime_snapshot.contains("files") && runtime_snapshot["files"].is_array()
            ? runtime_snapshot["files"].size()
            : std::size_t{0});
    std::set<std::string> included;
    if (account_matched && persist_accessible &&
        runtime_snapshot.contains("files") && runtime_snapshot["files"].is_array()) {
        for (const auto& file : runtime_snapshot["files"]) {
            const auto md5 = lower_ascii(file.value("md5", std::string()));
            if (is_md5(md5) && cached.contains(md5) &&
                included.insert(md5).second) {
                auto copy = file;
                copy["md5"] = md5;
                files.push_back(std::move(copy));
            }
        }
    }
    filtered["files"] = std::move(files);
    const auto mapped_count = filtered["files"].size();
    filtered["mapped_count"] = mapped_count;
    const bool verified = account_matched && persist_accessible &&
                          completeness_proven && mapped_count > 0;
    filtered["source_count"] = verified ? mapped_count : runtime_source_count;
    filtered["complete"] = verified;
    filtered["status"] = filtered["files"].empty() ? "resource_unmapped"
                                                    : "supported";
    if (!account_matched) {
        filtered["reason"] = "wechat_account_not_in_runtime";
    } else if (!persist_accessible) {
        filtered["reason"] = "persist_cache_access_denied";
    } else if (filtered["files"].empty()) {
        filtered["reason"] = "runtime_persist_no_match";
    } else if (filtered["complete"].get<bool>()) {
        filtered["reason"] = "runtime_persist_complete";
    } else {
        filtered["reason"] = "runtime_persist_partial";
    }
    return filtered;
}

BridgeDispatcher::Json filter_wechat_runtime_snapshot_to_persist(
    const BridgeDispatcher::Json& runtime_snapshot,
    const std::filesystem::path& user_root, bool account_matched,
    bool completeness_proven) {
    const auto persist = user_root / L"business" / L"emoticon" / L"Persist";
    std::vector<std::string> cached;
    std::error_code error;
    bool persist_accessible = true;
    if (std::filesystem::exists(persist, error)) {
        std::filesystem::recursive_directory_iterator iterator(
            persist, std::filesystem::directory_options::skip_permission_denied,
            error);
        const std::filesystem::recursive_directory_iterator end;
        if (error) persist_accessible = false;
        while (persist_accessible && iterator != end) {
            if (iterator->is_regular_file(error)) {
                const auto name =
                    lower_ascii(path_utf8(iterator->path().filename()));
                if (is_md5(name)) cached.push_back(name);
            }
            if (error) {
                persist_accessible = false;
                break;
            }
            iterator.increment(error);
            if (error) persist_accessible = false;
        }
    } else if (error) {
        persist_accessible = false;
    }
    return reconcile_wechat_runtime_mapping(
        runtime_snapshot, cached, account_matched, persist_accessible,
        completeness_proven);
}

bool wechat_runtime_version_supported(std::string_view version) {
    return version == kSupportedWechatVersion;
}

bool wechat_runtime_generic_scan_supported(std::string_view version) {
    if (!version.starts_with("4.")) return false;
    int parts = 1;
    bool has_digit = false;
    for (const char value : version) {
        if (value >= '0' && value <= '9') {
            has_digit = true;
            continue;
        }
        if (value != '.' || !has_digit) return false;
        ++parts;
        has_digit = false;
    }
    return has_digit && parts == 4;
}

BridgeDispatcher::Json validate_wechat_sticker_resource(
    std::string_view expected_md5, std::string_view url,
    const std::vector<unsigned char>& bytes) {
    const auto fail = [](std::string reason) {
        return BridgeDispatcher::Json{{"ok", false}, {"reason", std::move(reason)}};
    };
    if (!is_md5(expected_md5)) return fail("invalid_resource_id");
    const auto lowered = lower_ascii(std::string(url));
    const bool direct_prefix =
        lowered.rfind("https://" + std::string(kWechatHost) +
                          std::string(kWechatPath) + "?",
                      0) == 0 ||
        lowered.rfind("http://" + std::string(kWechatHost) +
                          std::string(kWechatPath) + "?",
                      0) == 0 ||
        lowered.rfind("https://" + std::string(kWechatHost) +
                          std::string(kWechatAlternatePath) + "?",
                      0) == 0 ||
        lowered.rfind("http://" + std::string(kWechatHost) +
                          std::string(kWechatAlternatePath) + "?",
                      0) == 0;
    if (!direct_prefix) {
        return fail("url_not_allowed");
    }
    const auto query = lowered.substr(
        lowered.find('?', 0) == std::string::npos
            ? lowered.size()
            : lowered.find('?', 0) + 1);
    std::string url_md5;
    std::size_t offset = 0;
    while (offset < query.size()) {
        const auto end = query.find('&', offset);
        const auto item = query.substr(offset, end == std::string::npos
                                                ? std::string::npos
                                                : end - offset);
        if (item.rfind("m=", 0) == 0) {
            url_md5 = item.substr(2, 32);
            break;
        }
        if (end == std::string::npos) break;
        offset = end + 1;
    }
    if (!is_md5(url_md5) || lower_ascii(std::string(expected_md5)) != url_md5) {
        return fail("resource_id_mismatch");
    }
    if (bytes.empty() || bytes.size() > kMaxWechatDownload) {
        return fail("response_too_large_or_empty");
    }
    if (lower_ascii(md5_bytes(bytes)) != lower_ascii(std::string(expected_md5))) {
        return fail("content_md5_mismatch");
    }
    const auto extension = image_extension(bytes);
    if (extension.empty()) return fail("unsupported_image_format");
    return {{"ok", true}, {"extension", extension}, {"bytes", bytes.size()}};
}

#ifdef _WIN32
std::vector<unsigned char> download_wechat_bytes(std::string_view url) {
    const auto wide_url = widen_utf8(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (wide_url.empty() ||
        !WinHttpCrackUrl(wide_url.c_str(), 0, 0, &parts) ||
        (parts.nScheme != INTERNET_SCHEME_HTTP &&
         parts.nScheme != INTERNET_SCHEME_HTTPS)) {
        throw std::runtime_error("wechat_url_invalid");
    }
    const std::string host = narrow_wide(
        std::wstring_view(parts.lpszHostName, parts.dwHostNameLength));
    const std::string path = narrow_wide(
        std::wstring_view(parts.lpszUrlPath, parts.dwUrlPathLength));
    const std::string extra = narrow_wide(
        std::wstring_view(parts.lpszExtraInfo, parts.dwExtraInfoLength));
    const bool direct = lower_ascii(host) == kWechatHost &&
                        is_wechat_direct_path(path);
    const bool encrypted = lower_ascii(host) == kWechatEncryptedHost &&
                           path == kWechatEncryptedPath;
    if ((!direct && !encrypted) ||
        extra.empty() || extra.front() != '?') {
        throw std::runtime_error("wechat_url_not_allowed");
    }
    HINTERNET session = WinHttpOpen(
        L"OhMyMemeNative/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HttpHandle session_holder(reinterpret_cast<void*>(session));
    if (!session) throw std::runtime_error("wechat_http_init_failed");
    WinHttpSetTimeouts(session, 3000, 3000, 15000, 15000);
    HINTERNET connection = WinHttpConnect(
        session, widen_utf8(host).c_str(), parts.nPort, 0);
    HttpHandle connection_holder(reinterpret_cast<void*>(connection));
    if (!connection) throw std::runtime_error("wechat_http_connect_failed");
    const auto request_path = widen_utf8(path + extra);
    HINTERNET request = WinHttpOpenRequest(
        connection, L"GET", request_path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    HttpHandle request_holder(reinterpret_cast<void*>(request));
    DWORD disable_redirects = WINHTTP_DISABLE_REDIRECTS;
    if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE,
                                      &disable_redirects,
                                      sizeof(disable_redirects)) ||
        !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        throw std::runtime_error("wechat_http_request_failed");
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE |
                                 WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX) ||
        status < 200 || status >= 300) {
        throw std::runtime_error("wechat_http_status");
    }
    DWORD content_length = 0;
    DWORD length_size = sizeof(content_length);
    if (WinHttpQueryHeaders(request,
                            WINHTTP_QUERY_CONTENT_LENGTH |
                                WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &content_length,
                            &length_size, WINHTTP_NO_HEADER_INDEX) &&
        content_length > kMaxWechatDownload) {
        throw std::runtime_error("wechat_response_too_large");
    }
    std::vector<unsigned char> bytes;
    bytes.reserve(content_length > 0 ? content_length : 64U * 1024U);
    std::array<unsigned char, 64U * 1024U> buffer{};
    while (true) {
        DWORD read = 0;
        if (!WinHttpReadData(request, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) {
            throw std::runtime_error("wechat_http_read_failed");
        }
        if (read == 0) break;
        if (bytes.size() + read > kMaxWechatDownload) {
            throw std::runtime_error("wechat_response_too_large");
        }
        bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + read);
    }
    return bytes;
}
#endif

struct StagedSticker {
    std::string md5;
    std::filesystem::path path;
};

std::vector<StagedSticker> stage_runtime_files(
    const BridgeDispatcher::Json& files,
    const std::filesystem::path& staging_directory, std::size_t& failed) {
    std::vector<StagedSticker> staged;
    std::error_code error;
    std::filesystem::create_directories(staging_directory, error);
    for (const auto& file : files) {
        const auto md5 = file.value("md5", std::string());
        const auto url = file.value("url", std::string());
        try {
            const auto decoded = fetch_wechat_sticker_with_retry(
                md5, url, file.value("aes_key", std::string()),
                [](std::string_view resource_url) {
#ifdef _WIN32
                    return download_wechat_bytes(resource_url);
#else
                    return std::vector<unsigned char>{};
#endif
                });
            if (!decoded) {
                ++failed;
                continue;
            }
            const auto extension = image_extension(*decoded);
            const auto destination = staging_directory /
                                     (md5 + extension);
            const auto temporary = destination.wstring() + L".tmp";
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) throw std::runtime_error("wechat_stage_open_failed");
            output.write(reinterpret_cast<const char*>(decoded->data()),
                         static_cast<std::streamsize>(decoded->size()));
            output.close();
            std::filesystem::remove(destination, error);
            std::filesystem::rename(temporary, destination, error);
            if (error) throw std::runtime_error("wechat_stage_activate_failed");
            if (!probe_image(destination).valid) {
                std::filesystem::remove(destination, error);
                throw std::runtime_error("wechat_image_probe_failed");
            }
            staged.push_back({md5, destination});
        } catch (...) {
            ++failed;
        }
    }
    return staged;
}

BridgeDispatcher::Json inspect_wechat_environment(
    const std::filesystem::path& user_root) {
    const bool explicit_root = !user_root.empty();
    const auto root = explicit_root ? user_root : default_root();
    BridgeDispatcher::Json result{{"root", path_utf8(root)},
                                  {"root_source", explicit_root ? "explicit" : "default"},
                                  {"root_exists", std::filesystem::is_directory(root)},
                                  {"account_directory_count", 0},
                                  {"status", "resource_unmapped"},
                                  {"accounts", BridgeDispatcher::Json::array()},
                                  {"read_only", true}};
    if (root.empty() || !std::filesystem::is_directory(root)) {
        result["status"] = "not_found";
        result["reason"] = explicit_root ? "account_root_missing"
                                          : "default_root_missing";
        log_probe_summary("inspect_wechat_environment", result);
        return result;
    }
    const auto root_name = root.filename().wstring();
    if (root_name.rfind(L"wxid_", 0) == 0) {
        result["accounts"].push_back(inspect_account(root));
    } else {
        std::error_code error;
        for (std::filesystem::directory_iterator it(root, error), end;
             it != end && !error; it.increment(error)) {
            if (!it->is_directory(error)) {
                continue;
            }
            const auto name = it->path().filename().wstring();
            if (name.rfind(L"wxid_", 0) != 0) {
                continue;
            }
            result["account_directory_count"] =
                result.at("account_directory_count").get<std::size_t>() + 1;
            result["accounts"].push_back(inspect_account(it->path()));
        }
    }
    if (root_name.rfind(L"wxid_", 0) == 0) {
        result["account_directory_count"] = 1;
    }
    for (const auto& account : result["accounts"]) {
        if (account.at("status") == "supported") {
            result["status"] = "supported";
            break;
        }
        if (account.at("status") == "encrypted_index") {
            result["status"] = "encrypted_index";
        } else if (account.at("status") == "version_unsupported" &&
                   result.at("status") != "encrypted_index") {
            result["status"] = "version_unsupported";
        }
    }
    log_probe_summary("inspect_wechat_environment", result);
    return result;
}

BridgeDispatcher::Json list_wechat_stickers(const std::filesystem::path& user_root) {
    BridgeDispatcher::Json result{{"status", "resource_unmapped"},
                                  {"reason", "sticker_index_missing"},
                                  {"files", BridgeDispatcher::Json::array()},
                                  {"read_only", true}};
    if (user_root.empty() || !std::filesystem::is_directory(user_root)) {
        result["status"] = "not_found";
        result["reason"] = "account_root_missing";
        log_probe_summary("list_wechat_stickers", result);
        return result;
    }
    const auto account = inspect_account(user_root);
    result["status"] = account.at("status");
    result["reason"] = account.at("reason");
    result["account"] = account.at("id");
#ifdef _WIN32
    const auto runtime = scan_wechat_process(user_root);
    for (const auto key : {"pid", "version", "account_seen", "regions_scanned",
                           "memory_reads", "marker_chunks", "query_chunks",
                           "url_chunks", "module_base_found", "process_open_error",
                           "module_snapshot_error", "virtual_query_error",
                           "raw_key_scanned_bytes"}) {
        if (runtime.snapshot.contains(key)) result[key] = runtime.snapshot.at(key);
    }
    if (runtime.snapshot.value("status", std::string()) == "supported" &&
        runtime.account_seen) {
        result = runtime.snapshot;
        result["status"] = "supported";
        result["account"] = account.at("id");
        result["account_path"] = path_utf8(user_root);
    } else if (runtime.snapshot.value("reason", std::string()) ==
               "version_unsupported") {
        result["status"] = "version_unsupported";
        result["reason"] = "wechat_version_unsupported";
    } else if (runtime.snapshot.value("reason", std::string()) ==
               "wechat_not_running" &&
               account.at("status") == "encrypted_index") {
        result["status"] = "encrypted_index";
        result["reason"] = "wechat_not_running_encrypted_index";
    } else if (runtime.snapshot.value("reason", std::string()) ==
               "account_process_not_found" &&
               account.at("status") == "encrypted_index") {
        result["status"] = "encrypted_index";
        result["reason"] = "wechat_account_not_in_runtime";
    } else {
        result["reason"] = runtime.snapshot.value(
            "reason", std::string("runtime_mapping_unavailable"));
    }
#endif
    log_probe_summary("list_wechat_stickers", result);
    return result;
}

BridgeDispatcher::Json sync_wechat_stickers(
    const std::filesystem::path& user_root, Database& database,
    const std::filesystem::path& cache_directory) {
    std::scoped_lock operation_lock(wechat_operation_mutex);
    const auto listed = list_wechat_stickers(user_root);
    if (listed.at("status") != "supported" ||
        !listed.value("complete", false)) {
        auto blocked = listed;
        blocked["sync_available"] = false;
        log_probe_summary("sync_wechat_stickers", blocked);
        return blocked;
    }
    std::unordered_map<std::string, long long> previous;
    std::ifstream input(sync_manifest_path(cache_directory));
    if (input) {
        try {
            const auto json = nlohmann::json::parse(input);
            if (json.is_object()) {
                for (const auto& [key, value] : json.items()) {
                    if (value.is_number_integer()) {
                        previous.emplace(key, value.get<long long>());
                    }
                }
            }
        } catch (...) {
            previous.clear();
        }
    }
    const auto account = path_utf8(user_root.filename());
    const auto collection = database.get_or_create_source_collection(
        "微信收藏 - " + account, "wechat_source", "wechat:" + account);
    const auto staging = cache_directory / L".wechat-runtime-staging" /
                         staging_suffix();
    std::size_t failed = 0;
    const auto staged = stage_runtime_files(listed.at("files"), staging, failed);
    std::unordered_map<std::string, long long> current;
    std::size_t added = 0;
    std::size_t changed = 0;
    std::size_t imported = 0;
    std::size_t duplicates = 0;
    for (const auto& item : staged) {
        const auto found = previous.find(item.md5);
        if (found != previous.end()) {
            current[item.md5] = found->second;
            continue;
        }
        const auto result = import_meme_files(
            database, cache_directory, {{item.path, item.md5}}, collection);
        imported += result.value("imported", 0U);
        duplicates += result.value("duplicates", 0U);
        if (result.at("ids").empty()) {
            ++failed;
            continue;
        }
        current[item.md5] = result.at("ids").at(0).get<long long>();
        ++added;
    }
    std::size_t removed = 0;
    for (const auto& [md5, meme_id] : previous) {
        if (!current.contains(md5)) {
            ++removed;
            database.remove_from_collection(meme_id, collection);
        }
    }
    BridgeDispatcher::Json response{{"status", failed == 0 ? "synced" : "partial"},
                                    {"read_only", true},
                                    {"total", listed.at("files").size()},
                                    {"added", added},
                                    {"changed", changed},
                                    {"removed", removed},
                                    {"imported", imported},
                                    {"duplicates", duplicates},
                                    {"failed", failed},
                                    {"committed", true},
                                    {"rolled_back", false},
                                    {"collection", collection},
                                    {"sync_available", true}};
    std::error_code error;
    std::filesystem::create_directories(cache_directory, error);
    std::ofstream output(sync_manifest_path(cache_directory),
                         std::ios::trunc);
    if (output) {
        nlohmann::json manifest = nlohmann::json::object();
        for (const auto& [md5, meme_id] : current) manifest[md5] = meme_id;
        output << manifest.dump();
    }
    std::filesystem::remove_all(staging, error);
    log_probe_summary("sync_wechat_stickers", response);
    return response;
}

BridgeDispatcher::Json import_wechat_stickers(
    const std::filesystem::path& user_root, Database& database,
    const std::filesystem::path& cache_directory) {
    std::scoped_lock operation_lock(wechat_operation_mutex);
    const auto listed = list_wechat_stickers(user_root);
    if (listed.at("status") != "supported") {
        log_probe_summary("import_wechat_stickers", listed);
        return listed;
    }
    const auto staging = cache_directory / L".wechat-runtime-staging" /
                         staging_suffix();
    std::size_t failed = 0;
    const auto staged = stage_runtime_files(listed.at("files"), staging, failed);
    const auto account = path_utf8(user_root.filename());
    BridgeDispatcher::Json result{{"total", listed.at("files").size()},
                                  {"imported", 0},
                                  {"duplicates", 0},
                                  {"failed", failed},
                                  {"ids", BridgeDispatcher::Json::array()}};
    std::vector<ImportRecord> records;
    records.reserve(staged.size());
    for (const auto& item : staged) records.push_back({item.path, item.md5});
    std::optional<long long> collection;
    if (failed == 0) {
        collection = database.get_or_create_source_collection(
            "微信收藏 - " + account, "wechat_source", "wechat:" + account);
    }
    if (failed == 0 && !records.empty()) {
        const auto imported = import_meme_files_atomic(
            database, cache_directory, records, *collection);
        result["imported"] = imported.value("imported", 0U);
        result["duplicates"] = imported.value("duplicates", 0U);
        result["failed"] = result.value("failed", 0U) +
                            imported.value("failed", 0U);
        result["rolled_back"] = imported.value("rolled_back", false);
        if (!imported.value("rolled_back", false)) {
            for (const auto& id : imported.at("ids")) result["ids"].push_back(id);
        }
    } else if (failed > 0) {
        result["rolled_back"] = true;
    }
    std::error_code error;
    std::filesystem::remove_all(staging, error);
    result["status"] = "imported";
    result["committed"] = !result.value("rolled_back", false) &&
                           result.value("failed", 0U) == 0;
    if (result.value("rolled_back", false)) {
        result["status"] = "rolled_back";
    }
    if (collection) result["collection"] = *collection;
    result["source_count"] = listed.value("source_count", 0U);
    result["mapped_count"] = listed.value("mapped_count", 0U);
    result["complete"] = listed.value("complete", false);
    log_probe_summary("import_wechat_stickers_result", result);
    return result;
}

void bind_wechat_probe_api(BridgeDispatcher& bridge, Database& database,
                           const std::filesystem::path& cache_directory,
                           WechatRefreshCallback refresh_main,
                           WechatDirectorySelector select_directory) {
    bridge.bind("pick_wechat_directory",
                [select_directory](const auto& args) {
        if (!args.is_array() || !args.empty()) {
            throw std::invalid_argument("pick_wechat_directory arguments");
        }
        const auto root = select_directory ? select_directory()
                                           : std::filesystem::path{};
        return BridgeDispatcher::Json{{"ok", !root.empty()},
                                      {"cancelled", root.empty()},
                                      {"path", path_utf8(root)}};
    });
    bridge.bind("inspect_wechat_environment", [](const auto& args) {
        if (!args.is_array() || args.size() > 1 ||
            (args.size() == 1 && !args.at(0).is_string())) {
            throw std::invalid_argument("inspect_wechat_environment arguments");
        }
        const auto root = args.empty() ? std::filesystem::path{}
                                      : std::filesystem::path(args.at(0).get<std::string>());
        return inspect_wechat_environment(root);
    });
    bridge.bind("list_wechat_stickers", [](const auto& args) {
        if (!args.is_array() || args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("list_wechat_stickers arguments");
        }
        return list_wechat_stickers(
            std::filesystem::path(args.at(0).get<std::string>()));
    });
    bridge.bind("import_wechat_stickers",
                [&database, cache_directory, refresh_main](const auto& args) {
        if (!args.is_array() || args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("import_wechat_stickers arguments");
        }
        const auto root = std::filesystem::path(args.at(0).get<std::string>());
        auto response = import_wechat_stickers(root, database, cache_directory);
        if (refresh_main && response.value("committed", false)) {
            refresh_main();
        }
        return response;
    });
    bridge.bind("sync_wechat_stickers",
                [&database, cache_directory, refresh_main](const auto& args) {
        if (!args.is_array() || args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("sync_wechat_stickers arguments");
        }
        auto response = sync_wechat_stickers(
            std::filesystem::path(args.at(0).get<std::string>()), database,
            cache_directory);
        if (refresh_main &&
            (response.value("status", std::string()) == "synced" ||
             response.value("status", std::string()) == "partial")) {
            refresh_main();
        }
        return response;
    });
}

}  // namespace ohmymeme
