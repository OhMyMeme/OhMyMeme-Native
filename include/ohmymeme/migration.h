#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include <nlohmann/json.hpp>

namespace ohmymeme {

struct MigrationOptions {
    std::filesystem::path source_data;
    std::filesystem::path source_config;
    std::filesystem::path destination_data;
    std::filesystem::path destination_config;
    std::string legacy_machine_id;
    std::function<bool()> source_app_running;
};

// Reports whether a first-run copy migration can be offered safely.
bool legacy_migration_available(const MigrationOptions& options);

// Copies legacy data into an atomically activated Native data root.
nlohmann::json migrate_legacy_data(const MigrationOptions& options,
                                   bool confirmed);

// Detects a running legacy OhMyMeme executable without activating UI.
bool legacy_app_running();

}  // namespace ohmymeme
