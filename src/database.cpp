#include "ohmymeme/database.h"

#include <sqlite3.h>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ohmymeme {
namespace {

constexpr char kSchema[] = R"SQL(
CREATE TABLE IF NOT EXISTS memes (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    filename TEXT NOT NULL,
    file_hash TEXT NOT NULL DEFAULT '',
    original_name TEXT NOT NULL DEFAULT '',
    width INTEGER DEFAULT 0,
    height INTEGER DEFAULT 0,
    file_size INTEGER DEFAULT 0,
    mime_type TEXT DEFAULT 'image/png',
    sort_order INTEGER DEFAULT 0,
    stego_of_hash TEXT DEFAULT NULL,
    from_stego INTEGER DEFAULT 0,
    is_animated INTEGER DEFAULT NULL,
    created_at TEXT NOT NULL DEFAULT (datetime('now','localtime')),
    updated_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE TABLE IF NOT EXISTS tags (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE
);
CREATE TABLE IF NOT EXISTS meme_tags (
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
    PRIMARY KEY (meme_id, tag_id)
);
CREATE TABLE IF NOT EXISTS collections (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    name TEXT NOT NULL COLLATE NOCASE,
    parent_id INTEGER DEFAULT NULL REFERENCES collections(id) ON DELETE CASCADE,
    sort_order INTEGER DEFAULT 0,
    kind TEXT NOT NULL DEFAULT 'user',
    source_key TEXT DEFAULT NULL,
    is_hidden INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS meme_collections (
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    collection_id INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
    sort_order INTEGER DEFAULT 0,
    PRIMARY KEY (meme_id, collection_id)
);
CREATE TABLE IF NOT EXISTS favorites (
    meme_id INTEGER PRIMARY KEY REFERENCES memes(id) ON DELETE CASCADE,
    added_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE TABLE IF NOT EXISTS recent_uses (
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    used_at TEXT NOT NULL DEFAULT (datetime('now','localtime')),
    PRIMARY KEY (meme_id)
);
CREATE TABLE IF NOT EXISTS system_meme_orders (
    system_key TEXT NOT NULL,
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    sort_order INTEGER NOT NULL,
    PRIMARY KEY (system_key, meme_id)
);
CREATE TABLE IF NOT EXISTS suggestion_keywords (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    keyword TEXT NOT NULL,
    normalized_keyword TEXT NOT NULL,
    intent TEXT NOT NULL DEFAULT '',
    source TEXT NOT NULL,
    confidence REAL NOT NULL,
    model_id TEXT NOT NULL DEFAULT '',
    UNIQUE(meme_id, normalized_keyword, source, model_id)
);
CREATE TABLE IF NOT EXISTS suggestion_phrase_stats (
    normalized_phrase TEXT PRIMARY KEY,
    trigger_count INTEGER NOT NULL DEFAULT 0,
    success_count INTEGER NOT NULL DEFAULT 0,
    last_success_at TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS suggestion_feedback (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    phrase TEXT NOT NULL,
    normalized_phrase TEXT NOT NULL,
    intent TEXT NOT NULL DEFAULT '',
    meme_id INTEGER NOT NULL REFERENCES memes(id) ON DELETE CASCADE,
    file_hash TEXT NOT NULL,
    model_id TEXT NOT NULL DEFAULT '',
    client_kind TEXT NOT NULL DEFAULT '',
    created_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE TABLE IF NOT EXISTS suggestion_index_meta (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS suggestion_overrides (
    meme_id INTEGER PRIMARY KEY REFERENCES memes(id) ON DELETE CASCADE,
    disabled INTEGER NOT NULL DEFAULT 0,
    trigger_phrases_json TEXT NOT NULL DEFAULT '[]',
    excluded_phrases_json TEXT NOT NULL DEFAULT '[]',
    contexts_json TEXT NOT NULL DEFAULT '[]',
    updated_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE TABLE IF NOT EXISTS suggestion_semantic_documents (
    meme_id INTEGER PRIMARY KEY REFERENCES memes(id) ON DELETE CASCADE,
    file_hash TEXT NOT NULL,
    pipeline_version TEXT NOT NULL,
    model_contract TEXT NOT NULL,
    document_json TEXT NOT NULL,
    confidence REAL NOT NULL DEFAULT 0,
    failure_reason TEXT NOT NULL DEFAULT '',
    updated_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE INDEX IF NOT EXISTS idx_memes_hash ON memes(file_hash);
CREATE INDEX IF NOT EXISTS idx_memes_name ON memes(filename);
CREATE INDEX IF NOT EXISTS idx_recent_uses_at ON recent_uses(used_at);
CREATE INDEX IF NOT EXISTS idx_suggestion_keywords_phrase
ON suggestion_keywords(normalized_keyword, confidence DESC, meme_id ASC);
CREATE INDEX IF NOT EXISTS idx_suggestion_keywords_meme
ON suggestion_keywords(meme_id);
CREATE INDEX IF NOT EXISTS idx_suggestion_feedback_phrase
ON suggestion_feedback(normalized_phrase, meme_id, created_at DESC);
)SQL";

class Statement {
public:
    Statement(sqlite3* connection, const std::string& sql)
        : connection_(connection) {
        if (sqlite3_prepare_v2(connection, sql.c_str(), -1, &statement_, nullptr) !=
            SQLITE_OK) {
            throw std::runtime_error("failed to prepare SQLite statement: " +
                                     std::string(sqlite3_errmsg(connection)));
        }
    }

    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    sqlite3_stmt* get() const { return statement_; }

private:
    sqlite3* connection_;
    sqlite3_stmt* statement_ = nullptr;
};

std::runtime_error sqlite_error(sqlite3* connection, std::string_view action) {
    return std::runtime_error(std::string(action) + ": " +
                              sqlite3_errmsg(connection));
}

std::string utf8_path(const std::filesystem::path& path) {
    const auto wide = path.wstring();
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                         static_cast<int>(wide.size()), nullptr,
                                         0, nullptr, nullptr);
    if (size <= 0) {
        throw std::runtime_error("failed to encode database path");
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

void bind_value(sqlite3* connection, sqlite3_stmt* statement, int index,
                const nlohmann::json& value) {
    int result = SQLITE_OK;
    if (value.is_null()) {
        result = sqlite3_bind_null(statement, index);
    } else if (value.is_boolean()) {
        result = sqlite3_bind_int(statement, index, value.get<bool>() ? 1 : 0);
    } else if (value.is_number_integer()) {
        result = sqlite3_bind_int64(statement, index, value.get<sqlite3_int64>());
    } else if (value.is_number_unsigned()) {
        result = sqlite3_bind_int64(
            statement, index, static_cast<sqlite3_int64>(value.get<unsigned long long>()));
    } else if (value.is_number_float()) {
        result = sqlite3_bind_double(statement, index, value.get<double>());
    } else if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        result = sqlite3_bind_text(statement, index, text.c_str(),
                                   static_cast<int>(text.size()), SQLITE_TRANSIENT);
    } else {
        throw std::runtime_error("unsupported SQLite parameter type");
    }
    if (result != SQLITE_OK) {
        throw sqlite_error(connection, "failed to bind SQLite parameter");
    }
}

void bind_all(sqlite3* connection, sqlite3_stmt* statement,
              const nlohmann::json& params) {
    if (!params.is_array()) {
        throw std::runtime_error("SQLite parameters must be an array");
    }
    for (std::size_t index = 0; index < params.size(); ++index) {
        bind_value(connection, statement, static_cast<int>(index + 1),
                   params.at(index));
    }
}

nlohmann::json row_json(sqlite3_stmt* statement) {
    nlohmann::json row = nlohmann::json::object();
    const int count = sqlite3_column_count(statement);
    for (int index = 0; index < count; ++index) {
        const std::string name = sqlite3_column_name(statement, index);
        switch (sqlite3_column_type(statement, index)) {
            case SQLITE_INTEGER:
                row[name] = sqlite3_column_int64(statement, index);
                break;
            case SQLITE_FLOAT:
                row[name] = sqlite3_column_double(statement, index);
                break;
            case SQLITE_TEXT:
                row[name] = reinterpret_cast<const char*>(
                    sqlite3_column_text(statement, index));
                break;
            case SQLITE_BLOB: {
                const auto* data = static_cast<const unsigned char*>(
                    sqlite3_column_blob(statement, index));
                const int size = sqlite3_column_bytes(statement, index);
                row[name] = nlohmann::json::binary(
                    std::vector<std::uint8_t>(data, data + size));
                break;
            }
            default:
                row[name] = nullptr;
                break;
        }
    }
    return row;
}

std::string trim(std::string value) {
    const auto not_space = [](unsigned char character) {
        return !std::isspace(character);
    };
    value.erase(value.begin(),
                std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(),
                value.end());
    return value;
}

std::vector<std::string> string_vector(const std::string& encoded) {
    const auto value = nlohmann::json::parse(encoded, nullptr, false);
    if (!value.is_array()) {
        return {};
    }
    std::vector<std::string> result;
    result.reserve(value.size());
    for (const auto& item : value) {
        if (item.is_string() && !item.get_ref<const std::string&>().empty()) {
            result.push_back(item.get<std::string>());
        }
    }
    return result;
}

std::pair<std::string, std::optional<std::string>> collection_metadata(
    const std::string& name) {
    if (name == "快捷收藏") {
        return {"quick_collect_source", "quick_collect"};
    }
    constexpr std::string_view prefix = "QQ收藏 - ";
    if (name.starts_with(prefix) && name.size() > prefix.size()) {
        return {"qqnt_source", "qqnt:" + name.substr(prefix.size())};
    }
    constexpr std::string_view wechat_prefix = "微信收藏 - ";
    if (name.starts_with(wechat_prefix) && name.size() > wechat_prefix.size()) {
        return {"wechat_source", "wechat:" + name.substr(wechat_prefix.size())};
    }
    return {"user", std::nullopt};
}

}  // namespace

Database::Database(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        throw std::runtime_error("failed to create database directory");
    }
    const auto encoded_path = utf8_path(path);
    if (sqlite3_open_v2(encoded_path.c_str(), &connection_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        const auto failure = sqlite_error(connection_, "failed to open database");
        sqlite3_close(connection_);
        connection_ = nullptr;
        throw failure;
    }
    sqlite3_busy_timeout(connection_, 5000);
    execute("PRAGMA journal_mode=WAL;");
    execute("PRAGMA foreign_keys=ON;");
    execute(kSchema);
    ensure_column("memes", "sort_order", "INTEGER DEFAULT 0");
    ensure_column("memes", "stego_of_hash", "TEXT DEFAULT NULL");
    ensure_column("memes", "from_stego", "INTEGER DEFAULT 0");
    ensure_column("memes", "is_animated", "INTEGER DEFAULT NULL");
    ensure_column("collections", "parent_id",
                  "INTEGER DEFAULT NULL REFERENCES collections(id) ON DELETE CASCADE");
    ensure_column("collections", "sort_order", "INTEGER DEFAULT 0");
    ensure_column("collections", "kind", "TEXT NOT NULL DEFAULT 'user'");
    ensure_column("collections", "source_key", "TEXT DEFAULT NULL");
    ensure_column("collections", "is_hidden", "INTEGER NOT NULL DEFAULT 0");
    ensure_column("meme_collections", "sort_order", "INTEGER DEFAULT 0");
    execute("CREATE INDEX IF NOT EXISTS idx_memes_stego ON memes(stego_of_hash);");
    execute("CREATE INDEX IF NOT EXISTS idx_memes_animated ON memes(is_animated);");
    execute("CREATE INDEX IF NOT EXISTS idx_meme_collections_collection "
            "ON meme_collections(collection_id, sort_order, meme_id);");
    execute("CREATE INDEX IF NOT EXISTS idx_meme_tags_tag "
            "ON meme_tags(tag_id, meme_id);");
    execute("CREATE INDEX IF NOT EXISTS idx_memes_animated_sort "
            "ON memes(is_animated, sort_order, updated_at, id);");
    execute("UPDATE collections SET kind='quick_collect_source',"
            "source_key='quick_collect' WHERE parent_id IS NULL AND "
            "name='快捷收藏' AND (source_key IS NULL OR source_key='');");
    execute("UPDATE collections SET kind='qqnt_source',"
            "source_key='qqnt:' || substr(name,8) WHERE parent_id IS NULL AND "
            "name LIKE 'QQ收藏 - %' AND (source_key IS NULL OR source_key='');");
    execute("UPDATE collections SET kind='wechat_source',"
            "source_key='wechat:' || substr(name,9) WHERE parent_id IS NULL AND "
            "name LIKE '微信收藏 - %' AND (source_key IS NULL OR source_key='');");
    execute("CREATE UNIQUE INDEX IF NOT EXISTS idx_collections_source_key "
            "ON collections(source_key) WHERE source_key IS NOT NULL;");
}

Database::~Database() {
    if (connection_ != nullptr) {
        sqlite3_close(connection_);
    }
}

std::string Database::journal_mode() const { return text_scalar("PRAGMA journal_mode;"); }

bool Database::foreign_keys_enabled() const {
    return text_scalar("PRAGMA foreign_keys;") == "1";
}

std::set<std::string> Database::table_names() const {
    return string_set("SELECT name FROM sqlite_master WHERE type='table' AND "
                      "name NOT LIKE 'sqlite_%' ORDER BY name;");
}

std::set<std::string> Database::column_names(const std::string& table) const {
    const auto rows = query("SELECT name FROM pragma_table_info(?) ORDER BY cid;",
                            nlohmann::json::array({table}));
    std::set<std::string> result;
    for (const auto& row : rows) {
        result.insert(row.at("name").get<std::string>());
    }
    return result;
}

std::set<std::string> Database::index_names() const {
    return string_set("SELECT name FROM sqlite_master WHERE type='index' AND "
                      "name NOT LIKE 'sqlite_%' ORDER BY name;");
}

long long Database::add_meme(
    const std::string& filename, const std::string& file_hash, int width,
    int height, long long file_size, const std::string& mime_type,
    const std::string& original_name, const std::vector<std::string>& tags,
    const std::optional<std::string>& stego_of_hash, int from_stego,
    const std::optional<bool>& is_animated) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        execute_write(
            "INSERT INTO memes (filename,file_hash,width,height,file_size,"
            "mime_type,original_name,stego_of_hash,from_stego,is_animated) "
            "VALUES (?,?,?,?,?,?,?,?,?,?)",
            {filename, file_hash, width, height, file_size, mime_type,
             original_name,
             stego_of_hash ? nlohmann::json(*stego_of_hash) : nlohmann::json(nullptr),
             from_stego,
             is_animated ? nlohmann::json(*is_animated) : nlohmann::json(nullptr)});
        const auto id = sqlite3_last_insert_rowid(connection_);
        set_tags_locked(id, tags);
        execute("COMMIT;");
        return id;
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::delete_meme(long long meme_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("DELETE FROM memes WHERE id=?", {meme_id});
}

void Database::update_meme(long long meme_id, const nlohmann::json& fields) {
    static const std::set<std::string> allowed = {
        "filename",       "file_hash",   "width",       "height",
        "file_size",      "mime_type",   "original_name", "stego_of_hash",
        "from_stego",     "is_animated",
    };
    if (!fields.is_object()) {
        throw std::runtime_error("meme update must be an object");
    }
    std::string assignments;
    nlohmann::json params = nlohmann::json::array();
    for (const auto& [name, value] : fields.items()) {
        if (!allowed.contains(name)) {
            continue;
        }
        if (!assignments.empty()) {
            assignments += ",";
        }
        assignments += name + "=?";
        params.push_back(value);
    }
    if (assignments.empty()) {
        return;
    }
    assignments += ",updated_at=datetime('now','localtime')";
    params.push_back(meme_id);
    std::scoped_lock lock(write_mutex_);
    execute_write("UPDATE memes SET " + assignments + " WHERE id=?", params);
}

void Database::set_tags_locked(long long meme_id,
                               const std::vector<std::string>& tags) const {
    execute_write("DELETE FROM meme_tags WHERE meme_id=?", {meme_id});
    for (auto tag : tags) {
        tag = trim(std::move(tag));
        if (tag.empty()) {
            continue;
        }
        execute_write("INSERT OR IGNORE INTO tags(name) VALUES(?)", {tag});
        execute_write(
            "INSERT OR IGNORE INTO meme_tags(meme_id,tag_id) "
            "SELECT ?,id FROM tags WHERE name=? COLLATE NOCASE",
            {meme_id, tag});
    }
}

void Database::set_meme_tags(long long meme_id,
                             const std::vector<std::string>& tags) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        set_tags_locked(meme_id, tags);
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

std::vector<std::string> Database::meme_tags(long long meme_id) const {
    const auto rows = query(
        "SELECT t.name FROM tags t JOIN meme_tags mt ON mt.tag_id=t.id "
        "WHERE mt.meme_id=? ORDER BY t.name",
        {meme_id});
    std::vector<std::string> result;
    for (const auto& row : rows) {
        result.push_back(row.at("name").get<std::string>());
    }
    return result;
}

std::vector<std::string> Database::all_tags() const {
    const auto rows = query("SELECT name FROM tags ORDER BY name");
    std::vector<std::string> result;
    for (const auto& row : rows) {
        result.push_back(row.at("name").get<std::string>());
    }
    return result;
}

bool Database::toggle_favorite(long long meme_id) {
    std::scoped_lock lock(write_mutex_);
    if (is_favorite(meme_id)) {
        execute_write("DELETE FROM favorites WHERE meme_id=?", {meme_id});
        return false;
    }
    execute_write("INSERT OR IGNORE INTO favorites(meme_id) VALUES(?)", {meme_id});
    return true;
}

bool Database::is_favorite(long long meme_id) const {
    return !query("SELECT 1 AS found FROM favorites WHERE meme_id=?", {meme_id})
                .empty();
}

std::set<long long> Database::favorite_ids() const {
    std::set<long long> result;
    for (const auto& row : query("SELECT meme_id FROM favorites")) {
        result.insert(row.at("meme_id").get<long long>());
    }
    return result;
}

long long Database::create_collection(
    const std::string& name, const std::optional<long long>& parent_id) {
    std::scoped_lock lock(write_mutex_);
    const auto existing = parent_id
                              ? query("SELECT id FROM collections WHERE name=? "
                                      "COLLATE NOCASE AND parent_id=? LIMIT 1",
                                      {name, *parent_id})
                              : query("SELECT id FROM collections WHERE name=? "
                                      "COLLATE NOCASE AND parent_id IS NULL LIMIT 1",
                                      {name});
    if (!existing.empty()) {
        return existing.at(0).at("id").get<long long>();
    }
    const auto [kind, source_key] = collection_metadata(name);
    if (parent_id) {
        execute_write("INSERT INTO collections(name,parent_id) VALUES(?,?)",
                      {name, *parent_id});
    } else if (source_key) {
        execute_write("INSERT INTO collections(name,kind,source_key) VALUES(?,?,?)",
                      {name, kind, *source_key});
    } else {
        execute_write("INSERT INTO collections(name) VALUES(?)", {name});
    }
    return sqlite3_last_insert_rowid(connection_);
}

long long Database::get_or_create_source_collection(
    const std::string& raw_name, const std::string& kind,
    const std::string& source_key) {
    const auto name = trim(raw_name);
    if (name.empty() || source_key.empty() ||
        (kind != "qqnt_source" && kind != "quick_collect_source" &&
         kind != "wechat_source")) {
        throw std::invalid_argument("invalid_source_collection");
    }
    std::scoped_lock lock(write_mutex_);
    const auto existing = query(
        "SELECT id FROM collections WHERE source_key=? LIMIT 1", {source_key});
    if (!existing.empty()) {
        return existing.at(0).at("id").get<long long>();
    }
    execute_write("INSERT INTO collections(name,kind,source_key) VALUES(?,?,?)",
                  {name, kind, source_key});
    return sqlite3_last_insert_rowid(connection_);
}

long long Database::create_collection_with_memes(
    const std::string& raw_name, const std::vector<long long>& meme_ids) {
    const auto name = trim(raw_name);
    if (name.empty()) {
        throw std::invalid_argument("collection_name_required");
    }
    const std::set<long long> unique_ids(meme_ids.begin(), meme_ids.end());
    if (unique_ids.empty()) {
        throw std::invalid_argument("meme_selection_required");
    }

    std::scoped_lock lock(write_mutex_);
    if (!query("SELECT id FROM collections WHERE name=? COLLATE NOCASE "
               "AND parent_id IS NULL LIMIT 1",
               {name})
             .empty()) {
        throw std::invalid_argument("collection_exists");
    }
    for (const auto meme_id : unique_ids) {
        if (query("SELECT id FROM memes WHERE id=? AND stego_of_hash IS NULL",
                  {meme_id})
                .empty()) {
            throw std::invalid_argument("meme_not_found");
        }
    }

    execute("BEGIN IMMEDIATE;");
    try {
        execute_write("INSERT INTO collections(name) VALUES(?)", {name});
        const auto collection_id = sqlite3_last_insert_rowid(connection_);
        for (const auto meme_id : unique_ids) {
            execute_write(
                "INSERT INTO meme_collections(meme_id,collection_id) VALUES(?,?)",
                {meme_id, collection_id});
        }
        execute("COMMIT;");
        return collection_id;
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::add_to_collection(long long meme_id, long long collection_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("INSERT OR IGNORE INTO meme_collections(meme_id,collection_id) "
                  "VALUES(?,?)",
                  {meme_id, collection_id});
}

void Database::remove_from_collection(long long meme_id, long long collection_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("DELETE FROM meme_collections WHERE meme_id=? AND collection_id=?",
                  {meme_id, collection_id});
}

void Database::rename_collection(long long collection_id,
                                 const std::string& raw_name) {
    const auto name = trim(raw_name);
    if (name.empty()) {
        throw std::invalid_argument("collection_name_required");
    }
    std::scoped_lock lock(write_mutex_);
    if (!query("SELECT id FROM collections WHERE id=? AND parent_id IS NULL",
               {collection_id})
             .size()) {
        throw std::invalid_argument("collection_not_found");
    }
    if (!query("SELECT id FROM collections WHERE id<>? AND parent_id IS NULL "
               "AND name=? COLLATE NOCASE LIMIT 1",
               {collection_id, name})
             .empty()) {
        throw std::invalid_argument("collection_exists");
    }
    execute_write("UPDATE collections SET name=? WHERE id=?", {name, collection_id});
}

void Database::set_collection_hidden(long long collection_id, bool hidden) {
    std::scoped_lock lock(write_mutex_);
    execute_write("UPDATE collections SET is_hidden=? WHERE id=? AND parent_id IS NULL",
                  {hidden, collection_id});
}

void Database::unhide_all_collections() {
    std::scoped_lock lock(write_mutex_);
    execute_write("UPDATE collections SET is_hidden=0");
}

nlohmann::json Database::meme_collections(long long meme_id) const {
    return query(
        "SELECT c.id,c.name,c.parent_id,c.kind,c.source_key,c.is_hidden FROM collections c "
        "JOIN meme_collections mc ON mc.collection_id=c.id "
        "WHERE mc.meme_id=? ORDER BY c.id",
        {meme_id});
}

void Database::move_meme_to_collection(long long meme_id, long long source_id,
                                       long long target_id) {
    if (source_id <= 0 || target_id <= 0 || source_id == target_id) {
        throw std::invalid_argument("invalid_collection_move");
    }

    std::scoped_lock lock(write_mutex_);
    if (query("SELECT id FROM collections WHERE id=?", {target_id}).empty()) {
        throw std::invalid_argument("target_collection_not_found");
    }
    if (query("SELECT 1 AS found FROM meme_collections "
              "WHERE meme_id=? AND collection_id=?",
              {meme_id, source_id})
            .empty()) {
        throw std::invalid_argument("source_membership_not_found");
    }

    execute("BEGIN IMMEDIATE;");
    try {
        execute_write(
            "INSERT OR IGNORE INTO meme_collections(meme_id,collection_id) "
            "VALUES(?,?)",
            {meme_id, target_id});
        execute_write(
            "DELETE FROM meme_collections WHERE meme_id=? AND collection_id=?",
            {meme_id, source_id});
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

nlohmann::json Database::collections() const {
    return query("SELECT id,name,parent_id,sort_order,kind,source_key,is_hidden "
                 "FROM collections "
                 "ORDER BY sort_order ASC,name");
}

nlohmann::json Database::collection(long long collection_id) const {
    const auto rows = query(
        "SELECT id,name,parent_id,sort_order,kind,source_key,is_hidden "
        "FROM collections WHERE id=?", {collection_id});
    return rows.empty() ? nlohmann::json(nullptr) : rows.at(0);
}

nlohmann::json Database::child_collections(long long parent_id) const {
    return query("SELECT id,name FROM collections WHERE parent_id=? "
                 "ORDER BY sort_order ASC,name",
                 {parent_id});
}

long long Database::count_collection_tree(long long collection_id) const {
    const auto rows = query(
        "WITH RECURSIVE collection_tree(id) AS (SELECT ? UNION ALL SELECT c.id "
        "FROM collections c JOIN collection_tree t ON c.parent_id=t.id) "
        "SELECT COUNT(DISTINCT mc.meme_id) AS count FROM meme_collections mc "
        "JOIN collection_tree t ON mc.collection_id=t.id",
        {collection_id});
    return rows.at(0).at("count").get<long long>();
}

int Database::collection_depth(long long collection_id) const {
    int depth = 0;
    auto current = collection_id;
    while (true) {
        const auto rows = query("SELECT parent_id FROM collections WHERE id=?",
                                {current});
        if (rows.empty() || rows.at(0).at("parent_id").is_null()) {
            return depth;
        }
        current = rows.at(0).at("parent_id").get<long long>();
        ++depth;
    }
}

void Database::delete_collection(long long collection_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("DELETE FROM collections WHERE id=?", {collection_id});
}

void Database::delete_all() {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        execute("DELETE FROM favorites; DELETE FROM recent_uses; "
                "DELETE FROM system_meme_orders; "
                "DELETE FROM meme_collections; DELETE FROM meme_tags; "
                "DELETE FROM memes; DELETE FROM collections; DELETE FROM tags;");
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

nlohmann::json Database::search(
    const std::string& keyword, const std::vector<std::string>& tags,
    const std::optional<long long>& collection_id, bool favorite_only,
    const std::optional<bool>& animated, int offset, int limit) const {
    std::vector<std::string> where = {
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='')"};
    nlohmann::json params = nlohmann::json::array();
    if (!keyword.empty()) {
        where.push_back("(m.filename LIKE ? OR m.original_name LIKE ?)");
        params.push_back("%" + keyword + "%");
        params.push_back("%" + keyword + "%");
    }
    if (!tags.empty()) {
        std::string placeholders;
        for (const auto& tag : tags) {
            placeholders += placeholders.empty() ? "?" : ",?";
            params.push_back(tag);
        }
        where.push_back("m.id IN (SELECT mt.meme_id FROM meme_tags mt JOIN tags t "
                        "ON t.id=mt.tag_id WHERE t.name IN (" +
                        placeholders +
                        ") GROUP BY mt.meme_id HAVING COUNT(DISTINCT t.id)=?)");
        params.push_back(tags.size());
    }
    if (collection_id) {
        where.push_back("m.id IN (SELECT meme_id FROM meme_collections WHERE "
                        "collection_id=?)");
        params.push_back(*collection_id);
    }
    if (favorite_only) {
        where.push_back("m.id IN (SELECT meme_id FROM favorites)");
    }
    if (animated) {
        where.push_back("COALESCE(m.is_animated,0)=?");
        params.push_back(*animated);
    }
    const bool system_order = !collection_id && animated.has_value();
    std::string sql = "SELECT m.* FROM memes m";
    if (system_order) {
        sql += " LEFT JOIN system_meme_orders smo ON smo.meme_id=m.id AND "
               "smo.system_key='" +
               std::string(*animated ? "animated" : "static") + "'";
    }
    sql += " WHERE ";
    for (std::size_t index = 0; index < where.size(); ++index) {
        if (index != 0) {
            sql += " AND ";
        }
        sql += where[index];
    }
    if (collection_id) {
        sql += " ORDER BY COALESCE((SELECT sort_order FROM meme_collections mc "
               "WHERE mc.meme_id=m.id AND mc.collection_id=?),m.sort_order) "
               "ASC,m.sort_order ASC,m.updated_at DESC,m.id ASC";
        params.push_back(*collection_id);
    } else if (system_order) {
        sql += " ORDER BY CASE WHEN smo.sort_order IS NULL THEN 1 ELSE 0 END "
               "ASC,smo.sort_order ASC,m.sort_order ASC,m.updated_at DESC,"
               "m.id ASC";
    } else {
        sql += " ORDER BY m.sort_order ASC,m.updated_at DESC,m.id ASC";
    }
    sql += " LIMIT ? OFFSET ?";
    params.push_back(limit);
    params.push_back(offset);
    return query(sql, params);
}

long long Database::count(const std::string& keyword,
                          const std::optional<long long>& collection_id,
                          bool favorite_only,
                          const std::optional<bool>& animated) const {
    std::vector<std::string> where = {
        "(stego_of_hash IS NULL OR stego_of_hash='')"};
    nlohmann::json params = nlohmann::json::array();
    if (!keyword.empty()) {
        where.push_back("(filename LIKE ? OR original_name LIKE ?)");
        params.push_back("%" + keyword + "%");
        params.push_back("%" + keyword + "%");
    }
    if (collection_id) {
        where.push_back("id IN (SELECT meme_id FROM meme_collections WHERE "
                        "collection_id=?)");
        params.push_back(*collection_id);
    }
    if (favorite_only) {
        where.push_back("id IN (SELECT meme_id FROM favorites)");
    }
    if (animated) {
        where.push_back("COALESCE(is_animated,0)=?");
        params.push_back(*animated);
    }
    std::string sql = "SELECT COUNT(*) AS count FROM memes WHERE ";
    for (std::size_t index = 0; index < where.size(); ++index) {
        if (index != 0) {
            sql += " AND ";
        }
        sql += where[index];
    }
    return query(sql, params).at(0).at("count").get<long long>();
}

nlohmann::json Database::get_by_hash(const std::string& file_hash) const {
    const auto rows = query("SELECT * FROM memes WHERE file_hash=? LIMIT 1",
                            {file_hash});
    return rows.empty() ? nlohmann::json(nullptr) : rows.at(0);
}

nlohmann::json Database::get_by_stego_of(const std::string& file_hash) const {
    const auto rows = query("SELECT * FROM memes WHERE stego_of_hash=? LIMIT 1",
                            {file_hash});
    return rows.empty() ? nlohmann::json(nullptr) : rows.at(0);
}

nlohmann::json Database::get_by_id(long long meme_id) const {
    const auto rows = query("SELECT * FROM memes WHERE id=?", {meme_id});
    return rows.empty() ? nlohmann::json(nullptr) : rows.at(0);
}

nlohmann::json Database::get_by_filename(const std::string& filename) const {
    const auto rows = query("SELECT * FROM memes WHERE filename=? LIMIT 1",
                            {filename});
    return rows.empty() ? nlohmann::json(nullptr) : rows.at(0);
}

nlohmann::json Database::all(int offset, int limit) const {
    return query("SELECT * FROM memes ORDER BY sort_order ASC,updated_at DESC,id ASC "
                 "LIMIT ? OFFSET ?",
                 {limit, offset});
}

nlohmann::json Database::recommendation_candidates(
    const std::string& text) const {
    const auto pattern = "%" + text + "%";
    return query(
        "SELECT m.id,m.file_hash,m.filename,m.original_name,"
        "CASE WHEN f.meme_id IS NULL THEN 0 ELSE 1 END AS suggestion_favorite,"
        "COALESCE(r.used_at,'') AS suggestion_recent_at,"
        "COALESCE((SELECT group_concat(name,char(31)) FROM ("
        "SELECT t.name AS name FROM tags t JOIN meme_tags mt ON mt.tag_id=t.id "
        "WHERE mt.meme_id=m.id ORDER BY t.name COLLATE NOCASE)),'') "
        "AS suggestion_tags FROM memes m "
        "LEFT JOIN favorites f ON f.meme_id=m.id "
        "LEFT JOIN recent_uses r ON r.meme_id=m.id "
        "WHERE (m.stego_of_hash IS NULL OR m.stego_of_hash='') AND ("
        "m.filename LIKE ? OR m.original_name LIKE ? OR "
        "(m.original_name<>'' AND ? LIKE '%' || m.original_name || '%') OR "
        "EXISTS(SELECT 1 FROM meme_tags mt JOIN tags t ON t.id=mt.tag_id "
        "WHERE mt.meme_id=m.id AND (t.name LIKE ? OR "
        "? LIKE '%' || t.name || '%'))) ORDER BY m.id ASC",
        {pattern, pattern, text, pattern, text});
}

nlohmann::json Database::embedding_sources() const {
    return query(
        "SELECT id,filename,file_hash,COALESCE(is_animated,0) AS is_animated "
        "FROM memes WHERE "
        "(stego_of_hash IS NULL OR stego_of_hash='') ORDER BY id ASC");
}

void Database::replace_suggestion_keywords(
    const std::string& model_id,
    const std::vector<SuggestionKeywordRecord>& records) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        execute_write(
            "DELETE FROM suggestion_keywords WHERE source<>'learned'");
        for (const auto& record : records) {
            if (record.meme_id <= 0 || record.keyword.empty() ||
                record.normalized_keyword.empty() || record.source.empty()) {
                continue;
            }
            execute_write(
                "INSERT OR REPLACE INTO suggestion_keywords("
                "meme_id,keyword,normalized_keyword,intent,source,confidence,"
                "model_id) VALUES(?,?,?,?,?,?,?)",
                {record.meme_id, record.keyword, record.normalized_keyword,
                 record.intent, record.source, record.confidence,
                 record.model_id.empty() ? model_id : record.model_id});
        }
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

std::vector<SuggestionKeywordRecord> Database::suggestion_keywords() const {
    const auto rows = query(
        "SELECT sk.meme_id,sk.keyword,sk.normalized_keyword,sk.intent,"
        "sk.source,sk.confidence,sk.model_id FROM suggestion_keywords sk "
        "JOIN memes m ON m.id=sk.meme_id WHERE "
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='') ORDER BY "
        "sk.normalized_keyword COLLATE NOCASE ASC,sk.confidence DESC,"
        "sk.meme_id ASC");
    std::vector<SuggestionKeywordRecord> records;
    records.reserve(rows.size());
    for (const auto& row : rows) {
        records.push_back({row.at("meme_id").get<long long>(),
                           row.at("keyword").get<std::string>(),
                           row.at("normalized_keyword").get<std::string>(),
                           row.at("intent").get<std::string>(),
                           row.at("source").get<std::string>(),
                           row.at("confidence").get<double>(),
                           row.at("model_id").get<std::string>()});
    }
    return records;
}

std::vector<SuggestionKeywordRecord>
Database::suggestion_keywords_for_phrase(
    const std::string& normalized_phrase) const {
    const auto rows = query(
        "SELECT sk.meme_id,sk.keyword,sk.normalized_keyword,sk.intent,"
        "sk.source,sk.confidence,sk.model_id FROM suggestion_keywords sk "
        "JOIN memes m ON m.id=sk.meme_id WHERE sk.normalized_keyword=? AND "
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='') ORDER BY "
        "sk.confidence DESC,sk.meme_id ASC",
        {normalized_phrase});
    std::vector<SuggestionKeywordRecord> records;
    records.reserve(rows.size());
    for (const auto& row : rows) {
        records.push_back({row.at("meme_id").get<long long>(),
                           row.at("keyword").get<std::string>(),
                           row.at("normalized_keyword").get<std::string>(),
                           row.at("intent").get<std::string>(),
                           row.at("source").get<std::string>(),
                           row.at("confidence").get<double>(),
                           row.at("model_id").get<std::string>()});
    }
    return records;
}

void Database::record_suggestion_trigger(
    const std::string& normalized_phrase) {
    if (normalized_phrase.empty()) {
        return;
    }
    std::scoped_lock lock(write_mutex_);
    execute_write(
        "INSERT INTO suggestion_phrase_stats(normalized_phrase,trigger_count) "
        "VALUES(?,1) ON CONFLICT(normalized_phrase) DO UPDATE SET "
        "trigger_count=trigger_count+1",
        {normalized_phrase});
}

void Database::record_suggestion_success(
    const std::string& phrase, const std::string& normalized_phrase,
    const std::string& intent, long long meme_id,
    const std::string& file_hash, const std::string& model_id,
    const std::string& client_kind) {
    if (normalized_phrase.empty() || meme_id <= 0 || file_hash.empty()) {
        return;
    }
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        execute_write(
            "INSERT INTO suggestion_feedback(phrase,normalized_phrase,intent,"
            "meme_id,file_hash,model_id,client_kind) VALUES(?,?,?,?,?,?,?)",
            {phrase, normalized_phrase, intent, meme_id, file_hash, model_id,
             client_kind});
        execute_write(
            "INSERT INTO suggestion_phrase_stats(normalized_phrase,"
            "trigger_count,success_count,last_success_at) VALUES(?,1,1,"
            "datetime('now','localtime')) ON CONFLICT(normalized_phrase) DO "
            "UPDATE SET success_count=success_count+1,last_success_at="
            "datetime('now','localtime')",
            {normalized_phrase});
        execute_write(
            "INSERT INTO suggestion_keywords(meme_id,keyword,"
            "normalized_keyword,intent,source,confidence,model_id) "
            "VALUES(?,?,?,?, 'learned',1.0,?) ON CONFLICT(meme_id,"
            "normalized_keyword,source,model_id) DO UPDATE SET keyword="
            "excluded.keyword,intent=excluded.intent,confidence=1.0",
            {meme_id, phrase.empty() ? normalized_phrase : phrase,
             normalized_phrase, intent, model_id});
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

int Database::suggestion_success_count(
    const std::string& normalized_phrase, long long meme_id) const {
    const auto rows = query(
        "SELECT COUNT(*) AS count FROM suggestion_feedback WHERE "
        "normalized_phrase=? AND meme_id=?",
        {normalized_phrase, meme_id});
    return rows.empty() ? 0 : rows.at(0).at("count").get<int>();
}

void Database::set_suggestion_index_meta(const std::string& key,
                                         const std::string& value) {
    if (key.empty()) {
        return;
    }
    std::scoped_lock lock(write_mutex_);
    execute_write(
        "INSERT INTO suggestion_index_meta(key,value) VALUES(?,?) ON "
        "CONFLICT(key) DO UPDATE SET value=excluded.value",
        {key, value});
}

std::string Database::suggestion_index_meta(const std::string& key) const {
    const auto rows =
        query("SELECT value FROM suggestion_index_meta WHERE key=?", {key});
    return rows.empty() ? std::string{} :
                          rows.at(0).at("value").get<std::string>();
}

void Database::set_suggestion_override(
    long long meme_id, bool disabled,
    const std::vector<std::string>& trigger_phrases,
    const std::vector<std::string>& excluded_phrases,
    const std::vector<std::string>& contexts) {
    if (meme_id <= 0) {
        return;
    }
    std::scoped_lock lock(write_mutex_);
    execute_write(
        "INSERT INTO suggestion_overrides(meme_id,disabled,"
        "trigger_phrases_json,excluded_phrases_json,contexts_json) "
        "VALUES(?,?,?,?,?) ON CONFLICT(meme_id) DO UPDATE SET "
        "disabled=excluded.disabled,trigger_phrases_json="
        "excluded.trigger_phrases_json,excluded_phrases_json="
        "excluded.excluded_phrases_json,contexts_json=excluded.contexts_json,"
        "updated_at=datetime('now','localtime')",
        {meme_id, disabled, nlohmann::json(trigger_phrases).dump(),
         nlohmann::json(excluded_phrases).dump(),
         nlohmann::json(contexts).dump()});
}

std::vector<SuggestionOverride> Database::suggestion_overrides() const {
    const auto rows = query(
        "SELECT so.meme_id,so.disabled,so.trigger_phrases_json,"
        "so.excluded_phrases_json,so.contexts_json FROM suggestion_overrides "
        "so JOIN memes m ON m.id=so.meme_id WHERE "
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='') ORDER BY so.meme_id");
    std::vector<SuggestionOverride> result;
    result.reserve(rows.size());
    for (const auto& row : rows) {
        result.push_back(
            {row.at("meme_id").get<long long>(),
             row.at("disabled").get<int>() != 0,
             string_vector(row.at("trigger_phrases_json").get<std::string>()),
             string_vector(row.at("excluded_phrases_json").get<std::string>()),
             string_vector(row.at("contexts_json").get<std::string>())});
    }
    return result;
}

void Database::upsert_suggestion_semantic_document(
    const SuggestionSemanticDocument& document) {
    if (document.meme_id <= 0 || document.file_hash.empty() ||
        document.pipeline_version.empty() || document.model_contract.empty()) {
        return;
    }
    std::scoped_lock lock(write_mutex_);
    execute_write(
        "INSERT INTO suggestion_semantic_documents(meme_id,file_hash,"
        "pipeline_version,model_contract,document_json,confidence,"
        "failure_reason) VALUES(?,?,?,?,?,?,?) ON CONFLICT(meme_id) DO UPDATE "
        "SET file_hash=excluded.file_hash,pipeline_version="
        "excluded.pipeline_version,model_contract=excluded.model_contract,"
        "document_json=excluded.document_json,confidence=excluded.confidence,"
        "failure_reason=excluded.failure_reason,updated_at="
        "datetime('now','localtime')",
        {document.meme_id, document.file_hash, document.pipeline_version,
         document.model_contract, document.document.dump(),
         document.confidence, document.failure_reason});
}

std::optional<SuggestionSemanticDocument>
Database::suggestion_semantic_document(long long meme_id) const {
    const auto rows = query(
        "SELECT meme_id,file_hash,pipeline_version,model_contract,document_json,"
        "confidence,failure_reason FROM suggestion_semantic_documents WHERE "
        "meme_id=?",
        {meme_id});
    if (rows.empty()) {
        return std::nullopt;
    }
    const auto& row = rows.at(0);
    auto document = nlohmann::json::parse(
        row.at("document_json").get<std::string>(), nullptr, false);
    if (document.is_discarded()) {
        document = nlohmann::json::object();
    }
    return SuggestionSemanticDocument{
        row.at("meme_id").get<long long>(),
        row.at("file_hash").get<std::string>(),
        row.at("pipeline_version").get<std::string>(),
        row.at("model_contract").get<std::string>(), std::move(document),
        row.at("confidence").get<double>(),
        row.at("failure_reason").get<std::string>()};
}

std::size_t Database::suggestion_semantic_document_count() const {
    const auto rows = query(
        "SELECT COUNT(*) AS count FROM suggestion_semantic_documents sd "
        "JOIN memes m ON m.id=sd.meme_id WHERE "
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='')");
    return rows.empty()
               ? 0
               : static_cast<std::size_t>(
                     rows.at(0).at("count").get<long long>());
}

nlohmann::json Database::system_memes(bool animated) const {
    const std::string key = animated ? "animated" : "static";
    return query(
        "SELECT m.* FROM memes m LEFT JOIN system_meme_orders smo ON "
        "smo.meme_id=m.id AND smo.system_key=? WHERE "
        "(m.stego_of_hash IS NULL OR m.stego_of_hash='') AND "
        "COALESCE(m.is_animated,0)=? ORDER BY CASE WHEN smo.sort_order IS NULL "
        "THEN 1 ELSE 0 END ASC,smo.sort_order ASC,m.sort_order ASC,"
        "m.updated_at DESC,m.id ASC",
        {key, animated});
}

void Database::reorder_memes(const std::vector<long long>& meme_ids) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        for (std::size_t index = 0; index < meme_ids.size(); ++index) {
            execute_write("UPDATE memes SET sort_order=? WHERE id=?",
                          {index, meme_ids[index]});
        }
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::reorder_system_memes(
    bool animated, const std::vector<long long>& meme_ids) {
    const std::string key = animated ? "animated" : "static";
    std::set<long long> requested(meme_ids.begin(), meme_ids.end());
    if (requested.size() != meme_ids.size()) {
        throw std::invalid_argument("duplicate_system_meme");
    }

    std::set<long long> expected;
    for (const auto& row : system_memes(animated)) {
        expected.insert(row.at("id").get<long long>());
    }
    if (requested != expected) {
        throw std::invalid_argument("invalid_system_meme_order");
    }

    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        execute_write("DELETE FROM system_meme_orders WHERE system_key=?",
                      {key});
        for (std::size_t index = 0; index < meme_ids.size(); ++index) {
            execute_write(
                "INSERT INTO system_meme_orders(system_key,meme_id,sort_order) "
                "VALUES(?,?,?)",
                {key, meme_ids[index], index});
        }
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::reorder_collections(
    const std::vector<long long>& collection_ids) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        for (std::size_t index = 0; index < collection_ids.size(); ++index) {
            execute_write("UPDATE collections SET sort_order=? WHERE id=?",
                          {index, collection_ids[index]});
        }
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::reorder_collection_members(
    long long collection_id, const std::vector<long long>& meme_ids) {
    std::scoped_lock lock(write_mutex_);
    execute("BEGIN IMMEDIATE;");
    try {
        for (std::size_t index = 0; index < meme_ids.size(); ++index) {
            execute_write("UPDATE meme_collections SET sort_order=? WHERE "
                          "meme_id=? AND collection_id=?",
                          {index, meme_ids[index], collection_id});
        }
        execute("COMMIT;");
    } catch (...) {
        execute("ROLLBACK;");
        throw;
    }
}

void Database::record_use(long long meme_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("INSERT OR REPLACE INTO recent_uses(meme_id,used_at) "
                  "VALUES(?,datetime('now','localtime'))",
                  {meme_id});
}

void Database::remove_from_recent(long long meme_id) {
    std::scoped_lock lock(write_mutex_);
    execute_write("DELETE FROM recent_uses WHERE meme_id=?", {meme_id});
}

nlohmann::json Database::recent(int limit, int offset) const {
    return query("SELECT m.* FROM memes m JOIN recent_uses r ON r.meme_id=m.id "
                 "WHERE (m.stego_of_hash IS NULL OR m.stego_of_hash='') "
                 "ORDER BY r.used_at DESC,m.id DESC LIMIT ? OFFSET ?",
                 {limit, offset});
}

void Database::execute(const char* sql) const {
    char* message = nullptr;
    if (sqlite3_exec(connection_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        const std::string detail = message != nullptr ? message : "unknown error";
        sqlite3_free(message);
        throw std::runtime_error("SQLite execution failed: " + detail);
    }
}

void Database::ensure_column(const std::string& table,
                             const std::string& column,
                             const std::string& definition) const {
    if (!column_names(table).contains(column)) {
        execute(("ALTER TABLE " + table + " ADD COLUMN " + column + " " +
                 definition + ";")
                    .c_str());
    }
}

void Database::execute_write(const std::string& sql,
                             const nlohmann::json& params) const {
    Statement statement(connection_, sql);
    bind_all(connection_, statement.get(), params);
    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        throw sqlite_error(connection_, "failed to execute SQLite write");
    }
}

nlohmann::json Database::query(const std::string& sql,
                               const nlohmann::json& params) const {
    Statement statement(connection_, sql);
    bind_all(connection_, statement.get(), params);
    nlohmann::json rows = nlohmann::json::array();
    int result = SQLITE_OK;
    while ((result = sqlite3_step(statement.get())) == SQLITE_ROW) {
        rows.push_back(row_json(statement.get()));
    }
    if (result != SQLITE_DONE) {
        throw sqlite_error(connection_, "failed to execute SQLite query");
    }
    return rows;
}

std::string Database::text_scalar(const char* sql) const {
    const auto rows = query(sql);
    if (rows.empty() || rows.at(0).empty()) {
        return {};
    }
    const auto& value = rows.at(0).begin().value();
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    return {};
}

std::set<std::string> Database::string_set(const char* sql) const {
    const auto rows = query(sql);
    std::set<std::string> result;
    for (const auto& row : rows) {
        if (!row.empty() && row.begin().value().is_string()) {
            result.insert(row.begin().value().get<std::string>());
        }
    }
    return result;
}

}  // namespace ohmymeme
