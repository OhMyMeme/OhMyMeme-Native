#include "ohmymeme/database.h"

#include <sqlite3.h>
#include <windows.h>
#include <psapi.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

void execute(sqlite3* connection, const char* sql) {
    char* message = nullptr;
    if (sqlite3_exec(connection, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        const std::string detail = message ? message : "SQLite error";
        sqlite3_free(message);
        throw std::runtime_error(detail);
    }
}

void populate(const std::filesystem::path& path, int count) {
    sqlite3* connection = nullptr;
    if (sqlite3_open(path.string().c_str(), &connection) != SQLITE_OK) {
        throw std::runtime_error("failed to open benchmark database");
    }
    try {
        execute(connection, "BEGIN IMMEDIATE;");
        execute(connection,
                "INSERT INTO collections(id,name,kind) VALUES(1,'Benchmark','user');"
                "INSERT INTO tags(id,name) VALUES(1,'tag-3');");
        sqlite3_stmt* meme = nullptr;
        sqlite3_stmt* membership = nullptr;
        sqlite3_stmt* tag = nullptr;
        sqlite3_prepare_v2(
            connection,
            "INSERT INTO memes(filename,file_hash,original_name,is_animated,"
            "sort_order,updated_at) VALUES(?,?,?,?,?,datetime('now'))",
            -1, &meme, nullptr);
        sqlite3_prepare_v2(
            connection,
            "INSERT INTO meme_collections(meme_id,collection_id,sort_order) "
            "VALUES(?,1,?)",
            -1, &membership, nullptr);
        sqlite3_prepare_v2(connection,
                           "INSERT INTO meme_tags(meme_id,tag_id) VALUES(?,1)",
                           -1, &tag, nullptr);
        for (int index = 0; index < count; ++index) {
            const auto filename = "benchmark-" + std::to_string(index) + ".png";
            const auto hash = "benchmark-hash-" + std::to_string(index);
            sqlite3_bind_text(meme, 1, filename.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(meme, 2, hash.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(meme, 3, filename.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(meme, 4, index % 5 == 0 ? 1 : 0);
            sqlite3_bind_int(meme, 5, index);
            if (sqlite3_step(meme) != SQLITE_DONE) {
                throw std::runtime_error("failed to insert benchmark meme");
            }
            sqlite3_reset(meme);
            sqlite3_clear_bindings(meme);
            const auto id = sqlite3_last_insert_rowid(connection);
            sqlite3_bind_int64(membership, 1, id);
            sqlite3_bind_int(membership, 2, index);
            if (sqlite3_step(membership) != SQLITE_DONE) {
                throw std::runtime_error("failed to insert benchmark membership");
            }
            sqlite3_reset(membership);
            sqlite3_clear_bindings(membership);
            if (index % 3 == 0) {
                sqlite3_bind_int64(tag, 1, id);
                if (sqlite3_step(tag) != SQLITE_DONE) {
                    throw std::runtime_error("failed to insert benchmark tag");
                }
                sqlite3_reset(tag);
                sqlite3_clear_bindings(tag);
            }
        }
        sqlite3_finalize(tag);
        sqlite3_finalize(membership);
        sqlite3_finalize(meme);
        execute(connection, "COMMIT;");
    } catch (...) {
        execute(connection, "ROLLBACK;");
        sqlite3_close(connection);
        throw;
    }
    sqlite3_close(connection);
}

void set_optimization_indexes(const std::filesystem::path& path, bool enabled) {
    sqlite3* connection = nullptr;
    if (sqlite3_open(path.string().c_str(), &connection) != SQLITE_OK) {
        throw std::runtime_error("failed to update benchmark indexes");
    }
    if (enabled) {
        execute(connection,
                "CREATE INDEX IF NOT EXISTS idx_meme_collections_collection "
                "ON meme_collections(collection_id,sort_order,meme_id);"
                "CREATE INDEX IF NOT EXISTS idx_meme_tags_tag "
                "ON meme_tags(tag_id,meme_id);"
                "CREATE INDEX IF NOT EXISTS idx_memes_animated_sort "
                "ON memes(is_animated,sort_order,updated_at,id);");
    } else {
        execute(connection,
                "DROP INDEX IF EXISTS idx_meme_collections_collection;"
                "DROP INDEX IF EXISTS idx_meme_tags_tag;"
                "DROP INDEX IF EXISTS idx_memes_animated_sort;");
    }
    sqlite3_close(connection);
}

template <typename Callback>
double measure_ms(Callback callback) {
    callback();
    constexpr int iterations = 20;
    const auto start = std::chrono::steady_clock::now();
    for (int index = 0; index < iterations; ++index) callback();
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start);
    return elapsed.count() / iterations;
}

nlohmann::json measure_queries(ohmymeme::Database& database, int count) {
    const int collection_offset = count > 200 ? count - 200 : 0;
    const int animated_count = (count + 4) / 5;
    const int animated_offset = animated_count > 100 ? animated_count - 100 : 0;
    return {
        {"collection_page_ms",
         measure_ms([&] {
             const auto rows = database.search("", {}, 1, false, std::nullopt,
                                               collection_offset, 100);
             (void)rows;
         })},
        {"animated_page_ms",
         measure_ms([&] {
             const auto rows = database.search("", {}, std::nullopt, false,
                                               true, animated_offset, 100);
             (void)rows;
         })},
        {"tag_page_ms",
         measure_ms([&] {
             const auto rows = database.search(
                 "", {"tag-3"}, std::nullopt, false, std::nullopt, 0, 100);
             (void)rows;
         })},
    };
}

nlohmann::json memory_snapshot() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(
            GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters))) {
        return nlohmann::json::object();
    }
    return {{"working_set_bytes", counters.WorkingSetSize},
            {"private_bytes", counters.PrivateUsage},
            {"peak_working_set_bytes", counters.PeakWorkingSetSize}};
}

}  // namespace

int main(int argc, char** argv) {
    const int count = argc > 1 ? std::stoi(argv[1]) : 10000;
    const auto root = std::filesystem::temp_directory_path() /
                      ("ohmymeme-native-database-benchmark-" +
                       std::to_string(GetCurrentProcessId()));
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto path = root / "memes.db";
    try {
        ohmymeme::Database database(path);
        populate(path, count);
        set_optimization_indexes(path, false);
        const auto baseline = measure_queries(database, count);
        set_optimization_indexes(path, true);
        const auto optimized = measure_queries(database, count);
        const auto report = nlohmann::json{
            {"schema", 1},
            {"items", count},
            {"baseline", baseline},
            {"optimized", optimized},
            {"memory", memory_snapshot()},
        };
        std::cout << report.dump(2) << '\n';
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        std::filesystem::remove_all(root, error);
        return 1;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
