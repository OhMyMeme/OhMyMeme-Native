#include "ohmymeme/migration.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

void prepare_source(const std::filesystem::path& root,
                    const std::filesystem::path& fixture_root) {
    std::filesystem::create_directories(root / "cache");
    std::filesystem::create_directories(root / "thumbnails");
    std::filesystem::create_directories(root / ".adb");
    std::filesystem::copy_file(fixture_root / "memes.db", root / "memes.db");
    std::filesystem::copy(fixture_root / "cache", root / "cache",
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(fixture_root / "meme-index.json",
                               root / "meme-index.json");
    std::ofstream(root / "thumbnails" / "1_150.png", std::ios::binary) << "thumb";
    std::ofstream(root / ".adb" / "adb.exe", std::ios::binary) << "adb";
}

}  // namespace

int main() {
    const std::filesystem::path fixture_root = TEST_FIXTURE_ROOT;
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-migration-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto source = root / "source";
    prepare_source(source, fixture_root);
    const auto source_db_before = read_file(source / "memes.db");
    const auto source_cache_before = read_file(source / "cache" / "a.png");
    const auto source_config = fixture_root / "legacy-config.json";

    ohmymeme::MigrationOptions options{
        .source_data = source,
        .source_config = source_config,
        .destination_data = root / "native-data",
        .destination_config = root / "native-config" / "config.json",
        .legacy_machine_id = "fixture-machine",
        .source_app_running = [] { return false; },
    };

    if (!ohmymeme::legacy_migration_available(options)) {
        return 1;
    }

    if (ohmymeme::migrate_legacy_data(options, false).at("status") !=
            "confirmation_required" ||
        std::filesystem::exists(options.destination_data)) {
        return 2;
    }

    auto running = options;
    running.source_app_running = [] { return true; };
    if (ohmymeme::migrate_legacy_data(running, true).at("status") !=
            "source_app_running" ||
        std::filesystem::exists(options.destination_data)) {
        return 3;
    }

    const auto result = ohmymeme::migrate_legacy_data(options, true);
    if (result.at("status") != "complete" ||
        !std::filesystem::exists(options.destination_data / "memes.db") ||
        !std::filesystem::exists(options.destination_data / "cache" / "a.png") ||
        !std::filesystem::exists(options.destination_data / "thumbnails" /
                                 "1_150.png") ||
        !std::filesystem::exists(options.destination_data / ".adb" / "adb.exe") ||
        !std::filesystem::exists(options.destination_data / "migration.json") ||
        !std::filesystem::exists(options.destination_config) ||
        read_file(options.destination_config).find("dpapi:") ==
            std::string::npos ||
        read_file(options.destination_data / "cache" / "a.png") !=
            source_cache_before ||
        read_file(source / "memes.db") != source_db_before) {
        return 4;
    }

    if (ohmymeme::legacy_migration_available(options)) {
        return 5;
    }

    if (ohmymeme::migrate_legacy_data(options, true).at("status") !=
        "already_migrated") {
        return 6;
    }

    const auto failure_root = root / "failure";
    const auto invalid_parent = failure_root / "not-a-directory";
    std::filesystem::create_directories(failure_root);
    std::ofstream(invalid_parent) << "file";
    auto failure = options;
    failure.destination_data = failure_root / "native-data";
    failure.destination_config = invalid_parent / "config.json";
    const auto failed = ohmymeme::migrate_legacy_data(failure, true);
    if (failed.at("status") != "error" ||
        std::filesystem::exists(failure.destination_data) ||
        std::filesystem::exists(failure.destination_data.parent_path() /
                                "native-data.migration-staging") ||
        read_file(source / "memes.db") != source_db_before) {
        return 7;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
