#include "ohmymeme/database.h"

#include <sqlite3.h>

#include <filesystem>
#include <set>
#include <string>

namespace {

std::filesystem::path test_root() {
    return std::filesystem::temp_directory_path() /
           "ohmymeme-native-database-test";
}

bool contains_all(const std::set<std::string>& values,
                  const std::set<std::string>& expected) {
    for (const auto& value : expected) {
        if (!values.contains(value)) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    const auto root = test_root();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto path = root / "memes.db";

    {
        ohmymeme::Database database(path);
        if (database.journal_mode() != "wal") {
            return 1;
        }
        if (!database.foreign_keys_enabled()) {
            return 2;
        }
        const std::set<std::string> tables = {
            "collections",             "favorites",
            "meme_collections",        "meme_tags",
            "memes",                   "recent_uses",
             "suggestion_feedback",     "suggestion_index_meta",
             "suggestion_keywords",     "suggestion_phrase_stats",
             "suggestion_overrides",    "suggestion_semantic_documents",
             "system_meme_orders",      "tags",
        };
        if (database.table_names() != tables) {
            return 3;
        }
        if (!contains_all(database.column_names("memes"),
                          {"sort_order", "stego_of_hash", "from_stego",
                           "is_animated"})) {
            return 4;
        }
        if (!contains_all(database.column_names("collections"),
                          {"parent_id", "sort_order"})) {
            return 5;
        }
        if (!contains_all(database.column_names("meme_collections"),
                          {"sort_order"})) {
            return 6;
        }
        if (!contains_all(database.column_names("system_meme_orders"),
                          {"system_key", "meme_id", "sort_order"})) {
            return 12;
        }
        if (!contains_all(database.index_names(),
                          {"idx_memes_hash", "idx_memes_name",
                           "idx_recent_uses_at", "idx_meme_collections_collection",
                           "idx_meme_tags_tag", "idx_memes_animated_sort"})) {
            return 7;
        }
    }

    {
        ohmymeme::Database reopened(path);
        if (reopened.table_names().size() != 14 ||
            !reopened.foreign_keys_enabled()) {
            return 8;
        }
    }

    const auto legacy_path = root / "legacy.db";
    sqlite3* legacy = nullptr;
    if (sqlite3_open(legacy_path.string().c_str(), &legacy) != SQLITE_OK) {
        return 9;
    }
    const char* legacy_schema =
        "CREATE TABLE memes ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT, filename TEXT NOT NULL, "
        "file_hash TEXT NOT NULL DEFAULT '', original_name TEXT NOT NULL "
        "DEFAULT '', width INTEGER DEFAULT 0, height INTEGER DEFAULT 0, "
        "file_size INTEGER DEFAULT 0, mime_type TEXT DEFAULT 'image/png', "
        "created_at TEXT NOT NULL DEFAULT (datetime('now','localtime')), "
        "updated_at TEXT NOT NULL DEFAULT (datetime('now','localtime')));"
        "CREATE TABLE collections (id INTEGER PRIMARY KEY AUTOINCREMENT, "
        "name TEXT NOT NULL COLLATE NOCASE);"
        "CREATE TABLE meme_collections (meme_id INTEGER NOT NULL, "
        "collection_id INTEGER NOT NULL, PRIMARY KEY(meme_id, collection_id));";
    if (sqlite3_exec(legacy, legacy_schema, nullptr, nullptr, nullptr) !=
        SQLITE_OK) {
        sqlite3_close(legacy);
        return 10;
    }
    sqlite3_close(legacy);
    {
        ohmymeme::Database migrated(legacy_path);
        if (!contains_all(migrated.column_names("memes"),
                          {"sort_order", "stego_of_hash", "from_stego",
                           "is_animated"}) ||
            !contains_all(migrated.column_names("collections"),
                          {"parent_id", "sort_order"}) ||
            !contains_all(migrated.column_names("meme_collections"),
                          {"sort_order"}) ||
            !contains_all(migrated.column_names("system_meme_orders"),
                          {"system_key", "meme_id", "sort_order"}) ||
            !contains_all(migrated.index_names(),
                          {"idx_memes_stego", "idx_memes_animated"})) {
            return 11;
        }
    }


    std::filesystem::remove_all(root, error);
    return 0;
}
