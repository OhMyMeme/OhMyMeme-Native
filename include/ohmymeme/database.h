#pragma once

#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct sqlite3;

namespace ohmymeme {

struct SuggestionKeywordRecord {
    long long meme_id = 0;
    std::string keyword;
    std::string normalized_keyword;
    std::string intent;
    std::string source;
    double confidence = 0.0;
    std::string model_id;
};

struct SuggestionOverride {
    long long meme_id = 0;
    bool disabled = false;
    std::vector<std::string> trigger_phrases;
    std::vector<std::string> excluded_phrases;
    std::vector<std::string> contexts;
};

struct SuggestionSemanticDocument {
    long long meme_id = 0;
    std::string file_hash;
    std::string pipeline_version;
    std::string model_contract;
    nlohmann::json document = nlohmann::json::object();
    double confidence = 0.0;
    std::string failure_reason;
};

class Database {
public:
    explicit Database(const std::filesystem::path& path);
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    // Returns the active SQLite journal mode.
    [[nodiscard]] std::string journal_mode() const;

    // Reports whether foreign-key enforcement is enabled for this connection.
    [[nodiscard]] bool foreign_keys_enabled() const;

    // Returns user table names from sqlite_master.
    [[nodiscard]] std::set<std::string> table_names() const;

    // Returns column names for one table.
    [[nodiscard]] std::set<std::string> column_names(
        const std::string& table) const;

    // Returns explicitly named schema indexes.
    [[nodiscard]] std::set<std::string> index_names() const;

    // Inserts a meme and its optional tags, returning the new row id.
    long long add_meme(const std::string& filename,
                       const std::string& file_hash = "", int width = 0,
                       int height = 0, long long file_size = 0,
                       const std::string& mime_type = "image/png",
                       const std::string& original_name = "",
                       const std::vector<std::string>& tags = {},
                       const std::optional<std::string>& stego_of_hash = {},
                       int from_stego = 0,
                       const std::optional<bool>& is_animated = {});

    void delete_meme(long long meme_id);
    void update_meme(long long meme_id, const nlohmann::json& fields);
    void set_meme_tags(long long meme_id,
                       const std::vector<std::string>& tags);
    [[nodiscard]] std::vector<std::string> meme_tags(long long meme_id) const;
    [[nodiscard]] std::vector<std::string> all_tags() const;

    [[nodiscard]] bool toggle_favorite(long long meme_id);
    [[nodiscard]] bool is_favorite(long long meme_id) const;
    // Returns all favorite meme ids for batch list formatting.
    [[nodiscard]] std::set<long long> favorite_ids() const;

    long long create_collection(
        const std::string& name,
        const std::optional<long long>& parent_id = std::nullopt);

    // Returns a stable source collection, creating it with its default name.
    long long get_or_create_source_collection(const std::string& name,
                                              const std::string& kind,
                                              const std::string& source_key);

    // Atomically creates one top-level collection and assigns its memes.
    long long create_collection_with_memes(
        const std::string& name, const std::vector<long long>& meme_ids);

    void add_to_collection(long long meme_id, long long collection_id);
    void remove_from_collection(long long meme_id, long long collection_id);
    void rename_collection(long long collection_id, const std::string& name);
    void set_collection_hidden(long long collection_id, bool hidden);
    void unhide_all_collections();

    // Returns the user collections containing one meme.
    [[nodiscard]] nlohmann::json meme_collections(long long meme_id) const;

    // Atomically moves one membership while preserving unrelated memberships.
    void move_meme_to_collection(long long meme_id, long long source_id,
                                 long long target_id);

    [[nodiscard]] nlohmann::json collections() const;
    [[nodiscard]] nlohmann::json collection(long long collection_id) const;
    [[nodiscard]] nlohmann::json child_collections(long long parent_id) const;
    [[nodiscard]] long long count_collection_tree(long long collection_id) const;
    [[nodiscard]] int collection_depth(long long collection_id) const;
    void delete_collection(long long collection_id);
    void delete_all();

    [[nodiscard]] nlohmann::json search(
        const std::string& keyword = "",
        const std::vector<std::string>& tags = {},
        const std::optional<long long>& collection_id = std::nullopt,
        bool favorite_only = false,
        const std::optional<bool>& animated = std::nullopt, int offset = 0,
        int limit = 100) const;
    [[nodiscard]] long long count(
        const std::string& keyword = "",
        const std::optional<long long>& collection_id = std::nullopt,
        bool favorite_only = false,
        const std::optional<bool>& animated = std::nullopt) const;
    [[nodiscard]] nlohmann::json get_by_hash(
        const std::string& file_hash) const;
    [[nodiscard]] nlohmann::json get_by_stego_of(
        const std::string& file_hash) const;
    [[nodiscard]] nlohmann::json get_by_id(long long meme_id) const;
    [[nodiscard]] nlohmann::json get_by_filename(
        const std::string& filename) const;
    [[nodiscard]] nlohmann::json all(int offset = 0, int limit = 100) const;

    // Returns read-only name, tag, favorite, and recent-use suggestion inputs.
    [[nodiscard]] nlohmann::json recommendation_candidates(
        const std::string& text) const;

    // Returns visible image identities for the separate embedding index.
    [[nodiscard]] nlohmann::json embedding_sources() const;

    // Atomically replaces model-derived suggestion keywords.
    void replace_suggestion_keywords(
        const std::string& model_id,
        const std::vector<SuggestionKeywordRecord>& records);
    [[nodiscard]] std::vector<SuggestionKeywordRecord> suggestion_keywords()
        const;
    [[nodiscard]] std::vector<SuggestionKeywordRecord>
    suggestion_keywords_for_phrase(const std::string& normalized_phrase) const;
    void record_suggestion_trigger(const std::string& normalized_phrase);
    void record_suggestion_success(const std::string& phrase,
                                   const std::string& normalized_phrase,
                                   const std::string& intent,
                                   long long meme_id,
                                   const std::string& file_hash,
                                   const std::string& model_id,
                                   const std::string& client_kind);
    [[nodiscard]] int suggestion_success_count(
        const std::string& normalized_phrase, long long meme_id) const;
    void set_suggestion_index_meta(const std::string& key,
                                   const std::string& value);
    [[nodiscard]] std::string suggestion_index_meta(
        const std::string& key) const;
    void set_suggestion_override(
        long long meme_id, bool disabled,
        const std::vector<std::string>& trigger_phrases,
        const std::vector<std::string>& excluded_phrases,
        const std::vector<std::string>& contexts);
    [[nodiscard]] std::vector<SuggestionOverride> suggestion_overrides() const;
    void upsert_suggestion_semantic_document(
        const SuggestionSemanticDocument& document);
    [[nodiscard]] std::optional<SuggestionSemanticDocument>
    suggestion_semantic_document(long long meme_id) const;
    [[nodiscard]] std::size_t suggestion_semantic_document_count() const;

    // Returns one complete automatic system collection in its local order.
    [[nodiscard]] nlohmann::json system_memes(bool animated) const;

    void reorder_memes(const std::vector<long long>& meme_ids);
    // Replaces one automatic system collection order after full validation.
    void reorder_system_memes(bool animated,
                              const std::vector<long long>& meme_ids);
    void reorder_collections(const std::vector<long long>& collection_ids);
    void reorder_collection_members(long long collection_id,
                                    const std::vector<long long>& meme_ids);
    void record_use(long long meme_id);
    void remove_from_recent(long long meme_id);
    [[nodiscard]] nlohmann::json recent(int limit = 50, int offset = 0) const;

private:
    void execute(const char* sql) const;
    void ensure_column(const std::string& table, const std::string& column,
                       const std::string& definition) const;
    void set_tags_locked(long long meme_id,
                         const std::vector<std::string>& tags) const;
    void execute_write(const std::string& sql,
                       const nlohmann::json& params = nlohmann::json::array()) const;
    [[nodiscard]] nlohmann::json query(
        const std::string& sql,
        const nlohmann::json& params = nlohmann::json::array()) const;
    [[nodiscard]] std::string text_scalar(const char* sql) const;
    [[nodiscard]] std::set<std::string> string_set(const char* sql) const;

    sqlite3* connection_ = nullptr;
    mutable std::mutex write_mutex_;
};

}  // namespace ohmymeme
