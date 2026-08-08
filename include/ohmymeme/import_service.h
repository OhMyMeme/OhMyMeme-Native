#pragma once

#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace ohmymeme {

class Database;

struct ImageInfo {
    bool valid = false;
    std::string extension;
    std::string mime_type;
    int width = 0;
    int height = 0;
    bool animated = false;
};

struct ImportRecord {
    std::filesystem::path path;
    std::string name;
};

struct ImportOptions {
    std::uint64_t max_cache_bytes = 0;
};

// Identifies supported images by file signature and reads core metadata.
ImageInfo probe_image(const std::filesystem::path& path);

// Imports files with SHA-256 naming, deduplication, and file rollback.
nlohmann::json import_meme_files(Database& database,
                                 const std::filesystem::path& cache_directory,
                                 const std::vector<ImportRecord>& records);
nlohmann::json import_meme_files(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id);

nlohmann::json import_meme_files_with_limits(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id,
    const ImportOptions& options);

// Imports one batch and compensates every database, membership, and file change on failure.
nlohmann::json import_meme_files_atomic(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id = std::nullopt);

nlohmann::json import_meme_files_atomic_with_limits(
    Database& database, const std::filesystem::path& cache_directory,
    const std::vector<ImportRecord>& records,
    const std::optional<long long>& collection_id,
    const ImportOptions& options);

// Registers supported files already present in the cache.
nlohmann::json rescan_cache(Database& database,
                            const std::filesystem::path& cache_directory);

}  // namespace ohmymeme
