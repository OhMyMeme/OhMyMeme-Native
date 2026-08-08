#include "ohmymeme/import_service.h"

#include "ohmymeme/database.h"
#include "ohmymeme/media_transform.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl.h>

#include <openssl/evp.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

std::mutex import_mutex;

struct TemporaryRestoredFile {
    std::filesystem::path path;

    ~TemporaryRestoredFile() {
        if (!path.empty()) {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    }
};

std::filesystem::path restore_stg3(const std::filesystem::path& source) {
    auto extension = source.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t value) { return std::towlower(value); });
    if (extension != L".gif") {
        return {};
    }
    static std::atomic_uint64_t sequence{0};
    const auto root = std::filesystem::temp_directory_path();
    const auto base = root /
                      (L"OhMyMemeNativeStg3Import-" +
                       std::to_wstring(GetCurrentProcessId()) + L"-" +
                       std::to_wstring(GetTickCount64()) + L"-" +
                       std::to_wstring(sequence.fetch_add(1)));
    if (!decode_stg3(source, base)) {
        return {};
    }
    if (std::filesystem::is_regular_file(base)) {
        return base;
    }
    const auto prefix = base.filename().wstring();
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        if (entry.is_regular_file() &&
            entry.path().filename().wstring().starts_with(prefix)) {
            return entry.path();
        }
    }
    return {};
}

std::vector<unsigned char> read_prefix(const std::filesystem::path& path,
                                       std::size_t maximum = 1024 * 1024) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    input.seekg(0, std::ios::end);
    const auto length = input.tellg();
    if (length <= 0) {
        return {};
    }
    const auto size = static_cast<std::size_t>(
        std::min<std::streamoff>(length, static_cast<std::streamoff>(maximum)));
    std::vector<unsigned char> bytes(size);
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    return bytes;
}

std::uint16_t little16(const unsigned char* value) {
    return static_cast<std::uint16_t>(value[0]) |
           (static_cast<std::uint16_t>(value[1]) << 8U);
}

std::uint32_t little24(const unsigned char* value) {
    return static_cast<std::uint32_t>(value[0]) |
           (static_cast<std::uint32_t>(value[1]) << 8U) |
           (static_cast<std::uint32_t>(value[2]) << 16U);
}

std::uint32_t little32(const unsigned char* value) {
    return static_cast<std::uint32_t>(value[0]) |
           (static_cast<std::uint32_t>(value[1]) << 8U) |
           (static_cast<std::uint32_t>(value[2]) << 16U) |
           (static_cast<std::uint32_t>(value[3]) << 24U);
}

std::uint32_t big32(const unsigned char* value) {
    return (static_cast<std::uint32_t>(value[0]) << 24U) |
           (static_cast<std::uint32_t>(value[1]) << 16U) |
           (static_cast<std::uint32_t>(value[2]) << 8U) |
           static_cast<std::uint32_t>(value[3]);
}

bool has_bytes(const std::vector<unsigned char>& bytes, std::size_t offset,
               std::string_view expected) {
    return offset + expected.size() <= bytes.size() &&
           std::equal(expected.begin(), expected.end(), bytes.begin() + offset);
}

bool png_animated(const std::vector<unsigned char>& bytes) {
    std::size_t offset = 8;
    while (offset + 12 <= bytes.size()) {
        const auto length = big32(bytes.data() + offset);
        if (has_bytes(bytes, offset + 4, "acTL")) {
            return true;
        }
        const auto next = offset + 12ULL + length;
        if (next <= offset || next > bytes.size()) {
            break;
        }
        offset = static_cast<std::size_t>(next);
    }
    return false;
}

bool gif_animated(const std::filesystem::path& path) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    bool animated = false;
    {
        ComPtr<IWICImagingFactory> factory;
        const HRESULT created = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory));
        if (SUCCEEDED(created)) {
            ComPtr<IWICBitmapDecoder> decoder;
            if (SUCCEEDED(factory->CreateDecoderFromFilename(
                    path.c_str(), nullptr, GENERIC_READ,
                    WICDecodeMetadataCacheOnLoad, &decoder))) {
                UINT frames = 0;
                if (SUCCEEDED(decoder->GetFrameCount(&frames))) {
                    animated = frames > 1;
                }
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return animated;
}

bool parse_webp(const std::vector<unsigned char>& bytes, ImageInfo& info) {
    if (bytes.size() < 20 || !has_bytes(bytes, 0, "RIFF") ||
        !has_bytes(bytes, 8, "WEBP")) {
        return false;
    }
    std::size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const auto size = little32(bytes.data() + offset + 4);
        const auto data = offset + 8;
        if (has_bytes(bytes, offset, "VP8X") && size >= 10 &&
            data + 10 <= bytes.size()) {
            info.animated = (bytes[data] & 0x02U) != 0;
            info.width = static_cast<int>(little24(bytes.data() + data + 4) + 1);
            info.height = static_cast<int>(little24(bytes.data() + data + 7) + 1);
            return true;
        }
        if (has_bytes(bytes, offset, "VP8L") && size >= 5 &&
            data + 5 <= bytes.size() && bytes[data] == 0x2f) {
            const auto b1 = bytes[data + 1];
            const auto b2 = bytes[data + 2];
            const auto b3 = bytes[data + 3];
            const auto b4 = bytes[data + 4];
            info.width = 1 + b1 + ((b2 & 0x3f) << 8U);
            info.height = 1 + (b2 >> 6U) + (b3 << 2U) + ((b4 & 0x0f) << 10U);
            return true;
        }
        if (has_bytes(bytes, offset, "VP8 ") && size >= 10 &&
            data + 10 <= bytes.size() && bytes[data + 3] == 0x9d &&
            bytes[data + 4] == 0x01 && bytes[data + 5] == 0x2a) {
            info.width = little16(bytes.data() + data + 6) & 0x3fff;
            info.height = little16(bytes.data() + data + 8) & 0x3fff;
            return true;
        }
        offset = data + size + (size & 1U);
    }
    return false;
}

bool parse_jpeg(const std::vector<unsigned char>& bytes, ImageInfo& info) {
    std::size_t offset = 2;
    while (offset + 9 < bytes.size()) {
        if (bytes[offset] != 0xff) {
            ++offset;
            continue;
        }
        while (offset < bytes.size() && bytes[offset] == 0xff) {
            ++offset;
        }
        if (offset >= bytes.size()) {
            break;
        }
        const auto marker = bytes[offset++];
        if (marker == 0xd8 || marker == 0xd9 || marker == 0x01) {
            continue;
        }
        if (offset + 2 > bytes.size()) {
            break;
        }
        const auto length = static_cast<std::size_t>(
            (bytes[offset] << 8U) | bytes[offset + 1]);
        if (length < 2 || offset + length > bytes.size()) {
            break;
        }
        const bool start_of_frame =
            (marker >= 0xc0 && marker <= 0xc3) ||
            (marker >= 0xc5 && marker <= 0xc7) ||
            (marker >= 0xc9 && marker <= 0xcb) ||
            (marker >= 0xcd && marker <= 0xcf);
        if (start_of_frame && length >= 7) {
            info.height = (bytes[offset + 3] << 8U) | bytes[offset + 4];
            info.width = (bytes[offset + 5] << 8U) | bytes[offset + 6];
            return true;
        }
        offset += length;
    }
    return false;
}

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to open import source");
    }
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("failed to initialize import hash");
    }
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto size = input.gcount();
        if (size > 0 &&
            EVP_DigestUpdate(context.get(), buffer.data(),
                             static_cast<std::size_t>(size)) != 1) {
            throw std::runtime_error("failed to hash import source");
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_size) != 1) {
        throw std::runtime_error("failed to finish import hash");
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_size; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

long long file_size_value(const std::filesystem::path& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? 0 : static_cast<long long>(size);
}

void increment(nlohmann::json& result, const char* key) {
    result[key] = result.at(key).get<long long>() + 1;
}

std::uint64_t cache_usage_bytes(const std::filesystem::path& directory) {
    std::uint64_t total = 0;
    std::error_code error;
    if (!std::filesystem::exists(directory, error)) return 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             directory, std::filesystem::directory_options::skip_permission_denied,
             error)) {
        if (!entry.is_regular_file(error)) continue;
        const auto size = entry.file_size(error);
        if (!error && total <= (std::numeric_limits<std::uint64_t>::max)() - size) {
            total += size;
        }
    }
    return total;
}

}  // namespace

ImageInfo probe_image(const std::filesystem::path& path) {
    const auto bytes = read_prefix(path);
    ImageInfo info;
    if (bytes.size() >= 24 && bytes[0] == 0x89 && has_bytes(bytes, 1, "PNG\r\n\x1a\n")) {
        info = {true, ".png", "image/png", static_cast<int>(big32(bytes.data() + 16)),
                static_cast<int>(big32(bytes.data() + 20)), png_animated(bytes)};
    } else if (bytes.size() >= 10 &&
               (has_bytes(bytes, 0, "GIF87a") || has_bytes(bytes, 0, "GIF89a"))) {
        info = {true, ".gif", "image/gif", little16(bytes.data() + 6),
                little16(bytes.data() + 8), gif_animated(path)};
    } else if (bytes.size() >= 12 && has_bytes(bytes, 0, "RIFF") &&
               has_bytes(bytes, 8, "WEBP")) {
        info = {true, ".webp", "image/webp", 0, 0, false};
        if (!parse_webp(bytes, info)) {
            info.valid = false;
        }
    } else if (bytes.size() >= 4 && bytes[0] == 0xff && bytes[1] == 0xd8) {
        info = {true, ".jpg", "image/jpeg", 0, 0, false};
        if (!parse_jpeg(bytes, info)) {
            info.valid = false;
        }
    } else if (bytes.size() >= 26 && has_bytes(bytes, 0, "BM")) {
        const auto width = static_cast<std::int32_t>(little32(bytes.data() + 18));
        const auto height = static_cast<std::int32_t>(little32(bytes.data() + 22));
        info = {width > 0 && height != 0, ".bmp", "image/bmp", width,
                height < 0 ? -height : height, false};
    }
    if (info.width <= 0 || info.height <= 0) {
        info.valid = false;
    }
    return info;
}

nlohmann::json import_meme_files(Database& database,
                                 const std::filesystem::path& cache_directory,
                                 const std::vector<ImportRecord>& records) {
    return import_meme_files(database, cache_directory, records, std::nullopt);
}

nlohmann::json import_meme_files(Database& database,
                                 const std::filesystem::path& cache_directory,
                                 const std::vector<ImportRecord>& records,
                                 const std::optional<long long>& collection_id) {
    return import_meme_files_with_limits(database, cache_directory, records,
                                         collection_id, {});
}

namespace {

nlohmann::json import_meme_files_with_limits_unlocked(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id,
    const ImportOptions& options) {
    nlohmann::json result = {{"total", records.size()},
                             {"imported", 0},
                             {"duplicates", 0},
                             {"failed", 0},
                             {"committed", false},
                             {"rolled_back", false},
                             {"ids", nlohmann::json::array()}};
    std::filesystem::create_directories(cache_directory);
    auto cache_bytes = cache_usage_bytes(cache_directory);
    for (const auto& record : records) {
        std::filesystem::path target;
        bool copied = false;
        TemporaryRestoredFile restored;
        try {
            restored.path = restore_stg3(record.path);
            const auto& import_path =
                restored.path.empty() ? record.path : restored.path;
            const auto hash = sha256_file(import_path);
            const auto duplicate = database.get_by_hash(hash);
            if (!duplicate.is_null()) {
                if (collection_id) {
                    database.add_to_collection(duplicate.at("id"), *collection_id);
                }
                result["ids"].push_back(duplicate.at("id"));
                increment(result, "duplicates");
                continue;
            }
            const auto info = probe_image(import_path);
            if (!info.valid) {
                increment(result, "failed");
                continue;
            }
            const auto incoming_size = static_cast<std::uint64_t>(
                (std::max)(0LL, file_size_value(import_path)));
            if (options.max_cache_bytes > 0 &&
                (incoming_size > options.max_cache_bytes ||
                 cache_bytes > options.max_cache_bytes - incoming_size)) {
                increment(result, "failed");
                result["cache_limit_exceeded"] = true;
                continue;
            }
            const auto filename = hash.substr(0, 16) + info.extension;
            target = cache_directory / filename;
            if (!std::filesystem::exists(target)) {
                auto temporary = target;
                temporary += L".native-import.tmp";
                std::error_code error;
                std::filesystem::remove(temporary, error);
                std::filesystem::copy_file(import_path, temporary);
                if (!MoveFileExW(temporary.c_str(), target.c_str(),
                                 MOVEFILE_WRITE_THROUGH)) {
                    std::filesystem::remove(temporary, error);
                    throw std::runtime_error("failed to activate imported file");
                }
                copied = true;
            }
            const auto name = record.name.empty()
                                  ? record.path.stem().string()
                                  : std::filesystem::path(record.name)
                                        .stem()
                                        .string();
            const auto id = database.add_meme(
                filename, hash, info.width, info.height, file_size_value(target),
                info.mime_type, name, {}, std::nullopt,
                restored.path.empty() ? 0 : 1, info.animated);
            if (collection_id) {
                database.add_to_collection(id, *collection_id);
            }
            if (copied) {
                cache_bytes += incoming_size;
            }
            result["ids"].push_back(id);
            increment(result, "imported");
        } catch (...) {
            if (copied && !target.empty()) {
                std::error_code error;
                std::filesystem::remove(target, error);
            }
            increment(result, "failed");
        }
    }
    result["committed"] = result.value("failed", 0U) == 0;
    return result;
}

}  // namespace

nlohmann::json import_meme_files_with_limits(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id,
    const ImportOptions& options) {
    std::scoped_lock lock(import_mutex);
    return import_meme_files_with_limits_unlocked(
        database, cache_directory, records, collection_id, options);
}

nlohmann::json import_meme_files_atomic(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id) {
    return import_meme_files_atomic_with_limits(database, cache_directory,
                                                records, collection_id, {});
}

nlohmann::json import_meme_files_atomic_with_limits(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id,
    const ImportOptions& options) {
    std::scoped_lock lock(import_mutex);
    const auto snapshot_ids = [](const nlohmann::json& rows) {
        std::set<long long> ids;
        for (const auto& row : rows) ids.insert(row.at("id").get<long long>());
        return ids;
    };
    const auto meme_limit = static_cast<int>((std::min)(
        database.count() + static_cast<long long>(records.size()) + 1,
        static_cast<long long>((std::numeric_limits<int>::max)())));
    const auto before_ids = snapshot_ids(database.all(0, meme_limit));
    std::set<long long> before_members;
    if (collection_id) {
        const auto member_limit = static_cast<int>((std::min)(
            database.count("", collection_id) +
                static_cast<long long>(records.size()) + 1,
            static_cast<long long>((std::numeric_limits<int>::max)())));
        before_members = snapshot_ids(database.search(
            "", {}, collection_id, false, std::nullopt, 0, member_limit));
    }

    auto result = import_meme_files_with_limits_unlocked(
        database, cache_directory, records, collection_id, options);
    if (result.value("failed", 0U) == 0) {
        result["committed"] = true;
        result["rolled_back"] = false;
        return result;
    }

    const auto after_rows = database.all(0, meme_limit);
    for (const auto& row : after_rows) {
        const auto id = row.at("id").get<long long>();
        if (before_ids.contains(id)) continue;
        const auto file = cache_directory /
                          row.at("filename").get<std::string>();
        database.delete_meme(id);
        std::error_code error;
        std::filesystem::remove(file, error);
    }
    if (collection_id) {
        const auto member_limit = static_cast<int>((std::min)(
            database.count("", collection_id) +
                static_cast<long long>(records.size()) + 1,
            static_cast<long long>((std::numeric_limits<int>::max)())));
        const auto members = database.search(
            "", {}, collection_id, false, std::nullopt, 0, member_limit);
        for (const auto& row : members) {
            const auto id = row.at("id").get<long long>();
            if (!before_members.contains(id)) {
                database.remove_from_collection(id, *collection_id);
            }
        }
    }
    result["imported"] = 0;
    result["duplicates"] = 0;
    result["ids"] = nlohmann::json::array();
    result["committed"] = false;
    result["rolled_back"] = true;
    return result;
}

nlohmann::json rescan_cache(Database& database,
                            const std::filesystem::path& cache_directory) {
    std::scoped_lock lock(import_mutex);
    nlohmann::json result = {{"scanned", 0},
                             {"imported", 0},
                             {"duplicates", 0},
                             {"failed", 0},
                             {"committed", true},
                             {"rolled_back", false}};
    if (!std::filesystem::exists(cache_directory)) {
        return result;
    }
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(cache_directory)) {
        if (!entry.is_regular_file() ||
            entry.path().filename().wstring().ends_with(L".native-import.tmp")) {
            continue;
        }
        increment(result, "scanned");
        try {
            const auto filename = entry.path().filename().string();
            if (!database.get_by_filename(filename).is_null()) {
                increment(result, "duplicates");
                continue;
            }
            const auto hash = sha256_file(entry.path());
            if (!database.get_by_hash(hash).is_null()) {
                increment(result, "duplicates");
                continue;
            }
            const auto info = probe_image(entry.path());
            if (!info.valid) {
                increment(result, "failed");
                continue;
            }
            database.add_meme(filename, hash, info.width, info.height,
                              file_size_value(entry.path()), info.mime_type,
                              entry.path().stem().string(), {}, std::nullopt, 0,
                              info.animated);
            increment(result, "imported");
        } catch (...) {
            increment(result, "failed");
        }
    }
    result["committed"] = result.value("failed", 0U) == 0;
    return result;
}

}  // namespace ohmymeme
