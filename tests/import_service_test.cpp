#include "ohmymeme/import_service.h"

#include "ohmymeme/database.h"
#include "ohmymeme/media_transform.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

int main() {
    const std::filesystem::path fixture_root = TEST_FIXTURE_ROOT;
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-import-service-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto cache = root / "cache";
    std::filesystem::create_directories(cache);
    std::filesystem::copy(fixture_root / "cache", cache,
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing);
    ohmymeme::Database database(root / "memes.db");

    const auto png = ohmymeme::probe_image(cache / "a.png");
    const auto gif = ohmymeme::probe_image(cache / "b.gif");
    const auto webp = ohmymeme::probe_image(cache / "c.webp");
    if (!png.valid || png.extension != ".png" || png.width != 4 ||
        png.height != 3 || png.animated || !gif.valid ||
        gif.extension != ".gif" || gif.width != 3 || gif.height != 2 ||
        !gif.animated || !webp.valid || webp.extension != ".webp" ||
        webp.width != 3 || webp.height != 2 || !webp.animated) {
        return 1;
    }

    const auto first_scan = ohmymeme::rescan_cache(database, cache);
    if (first_scan.at("imported") != 3 ||
        first_scan.at("committed") != true ||
        first_scan.at("rolled_back") != false || database.count() != 3 ||
        database.count("", std::nullopt, false, true) != 2) {
        return 2;
    }
    const auto second_scan = ohmymeme::rescan_cache(database, cache);
    if (second_scan.at("imported") != 0 ||
        second_scan.at("duplicates") != 3 ||
        second_scan.at("committed") != true ||
        second_scan.at("rolled_back") != false) {
        return 3;
    }

    const auto incoming = root / "incoming";
    std::filesystem::create_directories(incoming);
    std::filesystem::copy_file(cache / "a.png", incoming / "duplicate.bin");
    std::ofstream(incoming / "broken.dat", std::ios::binary) << "not an image";
    const auto quick_collection = database.create_collection("quick");
    const auto imported = ohmymeme::import_meme_files(
        database, cache,
        {{incoming / "duplicate.bin", "Duplicate"},
         {incoming / "broken.dat", "Broken"}},
        quick_collection);
    if (imported.at("duplicates") != 1 || imported.at("failed") != 1 ||
        imported.at("imported") != 0 || database.count() != 3) {
        return 4;
    }
    if (database.count("", quick_collection) != 1) {
        return 5;
    }

    const auto atomic_collection = database.create_collection("atomic");
    const auto atomic = ohmymeme::import_meme_files_atomic(
        database, cache,
        {{incoming / "duplicate.bin", "Duplicate"},
         {incoming / "broken.dat", "Broken"}},
        atomic_collection);
    if (atomic.value("rolled_back", false) != true ||
        atomic.value("committed", true) != false || database.count() != 3 ||
        database.count("", atomic_collection) != 0) {
        return 8;
    }

    const auto stego_root = root / "stego";
    const auto stego_cache = stego_root / "cache";
    std::filesystem::create_directories(stego_cache);
    const auto carrier = ohmymeme::prepare_copy_image(
        cache / "a.png", 3, 200, stego_root);
    ohmymeme::Database stego_database(stego_root / "memes.db");
    const auto stego_import = ohmymeme::import_meme_files(
        stego_database, stego_cache, {{carrier, "Hidden original.gif"}});
    if (stego_import.at("imported") != 1 || stego_database.count() != 1) {
        return 6;
    }
    const auto restored =
        stego_database.get_by_id(stego_import.at("ids").at(0).get<long long>());
    if (restored.at("from_stego") != 1 ||
        restored.at("mime_type") != "image/png" ||
        restored.at("original_name") != "Hidden original" ||
        std::filesystem::path(restored.at("filename").get<std::string>())
                .extension() != ".png" ||
        !std::filesystem::is_regular_file(
            stego_cache / restored.at("filename").get<std::string>())) {
        return 7;
    }

    const auto limited_root = root / "limited";
    const auto limited_cache = limited_root / "cache";
    ohmymeme::Database limited_database(limited_root / "memes.db");
    const auto limited = ohmymeme::import_meme_files_with_limits(
        limited_database, limited_cache, {{fixture_root / "cache" / "a.png", "A"}},
        std::nullopt, {1});
    if (limited.at("imported") != 0 || limited.at("failed") != 1 ||
        !limited.value("cache_limit_exceeded", false) ||
        limited_database.count() != 0) {
        return 9;
    }

    const auto concurrent_root = root / "concurrent";
    const auto concurrent_cache = concurrent_root / "cache";
    const auto concurrent_incoming = concurrent_root / "incoming";
    std::filesystem::create_directories(concurrent_incoming);
    const auto large = concurrent_incoming / "atomic-large.png";
    std::filesystem::copy_file(fixture_root / "cache" / "a.png", large);
    {
        std::ofstream output(large, std::ios::binary | std::ios::app);
        std::vector<char> block(1024 * 1024, 0);
        for (int index = 0; index < 32; ++index) {
            output.write(block.data(), static_cast<std::streamsize>(block.size()));
        }
        if (!output) {
            return 10;
        }
    }
    const auto invalid = concurrent_incoming / "invalid.bin";
    std::ofstream(invalid, std::ios::binary | std::ios::trunc) << "not an image";
    std::vector<ohmymeme::ImportRecord> concurrent_records;
    for (int index = 0; index < 64; ++index) {
        const auto path = concurrent_incoming /
                          ("concurrent-" + std::to_string(index) + ".png");
        std::filesystem::copy_file(fixture_root / "cache" / "a.png", path);
        std::ofstream(path, std::ios::binary | std::ios::app) << index;
        concurrent_records.push_back({path, "Concurrent"});
    }
    ohmymeme::Database concurrent_database(concurrent_root / "memes.db");
    nlohmann::json atomic_result;
    std::vector<long long> concurrent_ids;
    std::thread atomic_thread([&] {
        atomic_result = ohmymeme::import_meme_files_atomic(
            concurrent_database, concurrent_cache,
            {{large, "Atomic valid"}, {invalid, "Atomic invalid"}});
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::thread concurrent_thread([&] {
        for (const auto& record : concurrent_records) {
            const auto result = ohmymeme::import_meme_files(
                concurrent_database, concurrent_cache, {record});
            for (const auto& id : result.at("ids")) {
                concurrent_ids.push_back(id.get<long long>());
            }
        }
    });
    atomic_thread.join();
    concurrent_thread.join();
    if (!atomic_result.value("rolled_back", false) || concurrent_ids.empty()) {
        return 11;
    }
    for (const auto id : concurrent_ids) {
        const auto row = concurrent_database.get_by_id(id);
        if (row.is_null() ||
            !std::filesystem::is_regular_file(
                concurrent_cache / row.at("filename").get<std::string>())) {
            return 12;
        }
    }
    if (concurrent_database.count() !=
        static_cast<long long>(concurrent_ids.size())) {
        return 13;
    }

    const auto duplicate_root = root / "concurrent-duplicate";
    const auto duplicate_cache = duplicate_root / "cache";
    ohmymeme::Database duplicate_database(duplicate_root / "memes.db");
    std::atomic_bool begin_duplicate = false;
    nlohmann::json duplicate_left;
    nlohmann::json duplicate_right;
    const auto import_duplicate = [&](nlohmann::json& result) {
        while (!begin_duplicate.load()) {
            std::this_thread::yield();
        }
        result = ohmymeme::import_meme_files(
            duplicate_database, duplicate_cache, {{large, "Same hash"}});
    };
    std::thread duplicate_left_thread(import_duplicate,
                                      std::ref(duplicate_left));
    std::thread duplicate_right_thread(import_duplicate,
                                       std::ref(duplicate_right));
    begin_duplicate = true;
    duplicate_left_thread.join();
    duplicate_right_thread.join();
    if (duplicate_database.count() != 1 ||
        duplicate_left.value("imported", 0) +
                duplicate_right.value("imported", 0) !=
            1 ||
        duplicate_left.value("duplicates", 0) +
                duplicate_right.value("duplicates", 0) !=
            1) {
        return 14;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
