#pragma once

#include <filesystem>

#include <nlohmann/json.hpp>

namespace ohmymeme {

class Database;

// Builds and atomically writes a version 3 synchronization manifest.
nlohmann::json build_manifest(Database& database,
                              const std::filesystem::path& cache_directory,
                              const std::filesystem::path& output_path);

// Loads a manifest and upgrades the legacy flat version 2 collection shape.
nlohmann::json load_manifest(const std::filesystem::path& path);

}  // namespace ohmymeme
