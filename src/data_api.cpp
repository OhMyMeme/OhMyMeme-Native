#include "ohmymeme/data_api.h"

#include "ohmymeme/database.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/settings_api.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace ohmymeme {
namespace {

using Json = nlohmann::json;

void require_size(const Json& args, std::size_t size, const char* method) {
    if (!args.is_array() || args.size() != size) {
        throw std::invalid_argument(std::string(method) + " has invalid arguments");
    }
}

std::vector<std::string> string_list(const Json& value) {
    if (!value.is_array()) {
        throw std::invalid_argument("tags must be an array");
    }
    std::vector<std::string> result;
    for (const auto& item : value) {
        if (!item.is_string()) {
            throw std::invalid_argument("tag must be a string");
        }
        result.push_back(item.get<std::string>());
    }
    return result;
}

std::vector<long long> id_list(const Json& value) {
    if (!value.is_array()) {
        throw std::invalid_argument("ids must be an array");
    }
    std::vector<long long> result;
    for (const auto& item : value) {
        if (!item.is_number_integer()) {
            throw std::invalid_argument("id must be an integer");
        }
        result.push_back(item.get<long long>());
    }
    return result;
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return value;
}

Json format_memes(Database& database, const Json& rows, bool auto_play_gif) {
    Json result = Json::array();
    const auto favorites = database.favorite_ids();
    for (const auto& row : rows) {
        const auto filename = row.at("filename").get<std::string>();
        const auto mime_type = row.value("mime_type", std::string());
        auto name = row.value("original_name", std::string());
        if (name.empty()) {
            name = std::filesystem::path(filename).stem().string();
        }
        const auto lowered = lower(filename);
        const bool is_gif = mime_type.ends_with("gif") ||
                            lowered.ends_with(".gif");
        const auto id = row.at("id").get<long long>();
        result.push_back({
            {"id", id},
            {"filename", filename},
            {"name", name},
            {"file_hash", row.value("file_hash", std::string())},
            {"from_stego", row.value("from_stego", 0)},
            {"width", row.value("width", 0)},
            {"height", row.value("height", 0)},
            {"mime_type", mime_type},
            {"is_gif", is_gif},
            {"is_animated", row.value("is_animated", 0) != 0},
            {"favorited", favorites.contains(id)},
            {"auto_play_gif", auto_play_gif},
        });
    }
    return result;
}

bool source_collection(const Json& collection) {
    const auto kind = collection.value("kind", std::string("user"));
    return kind == "qqnt_source" || kind == "quick_collect_source" ||
           kind == "wechat_source";
}

std::optional<std::string> source_key_for_name(const std::string& name) {
    if (name == "快捷收藏") {
        return "quick_collect";
    }
    constexpr std::string_view prefix = "QQ收藏 - ";
    if (name.starts_with(prefix) && name.size() > prefix.size()) {
        return "qqnt:" + name.substr(prefix.size());
    }
    constexpr std::string_view wechat_prefix = "微信收藏 - ";
    if (name.starts_with(wechat_prefix) && name.size() > wechat_prefix.size()) {
        return "wechat:" + name.substr(wechat_prefix.size());
    }
    return std::nullopt;
}

std::optional<std::string> system_collection_key(long long id) {
    if (id == -3) return "recent";
    if (id == -1) return "all";
    if (id == -4) return "static";
    if (id == -5) return "animated";
    return std::nullopt;
}

bool system_collection_hidden(const Json& config, std::string_view key) {
    for (const auto& item : config.value("hidden_system_collections",
                                         Json::array())) {
        if (item.is_string() && item.get<std::string>() == key) {
            return true;
        }
    }
    return false;
}

Json collection_capabilities(Json item, const std::string& kind) {
    const bool user = kind == "user";
    const bool real = kind != "system";
    item["kind"] = kind;
    item["can_rename"] = real;
    item["can_delete"] = real;
    item["can_hide"] = true;
    item["can_move_members"] = user;
    item["can_remove_members"] = real;
    const auto id = item.at("id").get<long long>();
    item["can_sort"] = real || id == -1 || id == -4 || id == -5;
    return item;
}

Json visible_user_collections(Database& database, const Json& raw,
                              bool sources) {
    Json result = Json::array();
    for (const auto& collection : raw) {
        if (!collection.at("parent_id").is_null()) {
            continue;
        }
        if (collection.value("is_hidden", 0) != 0 ||
            source_collection(collection) != sources) {
            continue;
        }
        const auto name = collection.at("name").get<std::string>();
        const auto id = collection.at("id").get<long long>();
        Json item = collection_capabilities(
            {{"id", id},
             {"name", name},
             {"count", database.count("", id)},
             {"source_key", collection.value("source_key", Json(nullptr))},
             {"always_show", true}},
            collection.value("kind", std::string("user")));
        result.push_back(std::move(item));
    }
    return result;
}

bool movable_collection(Database& database, long long collection_id) {
    for (const auto& collection : database.collections()) {
        if (collection.at("id") != collection_id ||
            !collection.at("parent_id").is_null()) {
            continue;
        }
        return collection.value("kind", std::string("user")) == "user";
    }
    return false;
}

Json visible_collections(Database& database, SettingsStore& settings) {
    const auto recent_count = database.recent(9999).size();
    const auto config = settings.get();
    Json result = Json::array();
    if (recent_count > 0 && !system_collection_hidden(config, "recent")) {
        result.push_back(collection_capabilities(
            {{"id", -3}, {"name", "最近使用"}, {"count", recent_count},
             {"always_show", true}}, "system"));
    }
    const auto raw = database.collections();
    if (config.value("grouping_mode", "auto") == "manual") {
        if (!system_collection_hidden(config, "all")) {
            result.push_back(collection_capabilities(
                {{"id", -1}, {"name", "全部"}, {"count", database.count("")},
                 {"always_show", true}}, "system"));
        }
        const auto sources = visible_user_collections(database, raw, true);
        result.insert(result.end(), sources.begin(), sources.end());
        const auto user = visible_user_collections(database, raw, false);
        result.insert(result.end(), user.begin(), user.end());
        return result;
    }
    if (!system_collection_hidden(config, "static")) {
        result.push_back(collection_capabilities(
            {{"id", -4}, {"name", "普通表情"},
             {"count", database.count("", std::nullopt, false, false)},
             {"always_show", true}}, "system"));
    }
    if (!system_collection_hidden(config, "animated")) {
        result.push_back(collection_capabilities(
            {{"id", -5}, {"name", "动图"},
             {"count", database.count("", std::nullopt, false, true)},
             {"always_show", true}}, "system"));
    }
    const auto user = visible_user_collections(database, raw, false);
    result.insert(result.end(), user.begin(), user.end());
    return result;
}

Json search_result(Database& database, SettingsStore& settings,
                    const Json& args) {
    if (args.size() > 5) {
        throw std::invalid_argument("search_memes accepts at most five arguments");
    }
    std::string keyword;
    std::vector<std::string> tags;
    std::optional<long long> collection_id;
    if (!args.empty()) {
        if (!args.at(0).is_string()) {
            throw std::invalid_argument("keyword must be a string");
        }
        keyword = args.at(0).get<std::string>();
    }
    if (args.size() >= 2 && !args.at(1).is_null()) {
        tags = string_list(args.at(1));
    }
    if (args.size() >= 3 && !args.at(2).is_null()) {
        if (!args.at(2).is_number_integer()) {
            throw std::invalid_argument("collection id must be an integer");
        }
        collection_id = args.at(2).get<long long>();
    }
    int offset = 0;
    int limit = 200;
    if (args.size() >= 4 && !args.at(3).is_null()) {
        if (!args.at(3).is_number_integer()) {
            throw std::invalid_argument("offset must be an integer");
        }
        offset = args.at(3).get<int>();
    }
    if (args.size() >= 5 && !args.at(4).is_null()) {
        if (!args.at(4).is_number_integer()) {
            throw std::invalid_argument("limit must be an integer");
        }
        limit = args.at(4).get<int>();
    }
    if (offset < 0 || limit < 1 || limit > 200) {
        throw std::invalid_argument("invalid_page");
    }
    const bool all_only = collection_id == -1;
    const bool favorite_only = collection_id == -2;
    const bool recent_only = collection_id == -3;
    std::optional<bool> animated;
    if (collection_id == -5) {
        animated = true;
    } else if (collection_id == -4) {
        animated = false;
    }
    if (all_only || favorite_only || recent_only || animated.has_value()) {
        collection_id.reset();
    }
    const auto rows = recent_only
                          ? database.recent(limit, offset)
                          : database.search(keyword, tags, collection_id,
                                            favorite_only, animated, offset,
                                            limit);
    return format_memes(database, rows,
                        settings.get().value("auto_play_gif", true));
}

long long initial_collection_id(const Json& collections, const Json& config) {
    for (const auto& collection : collections) {
        if (collection.at("id") == -3 && collection.value("count", 0) > 0) {
            return -3;
        }
    }
    const auto preferred =
        config.value("grouping_mode", "auto") == "manual" ? -1LL : -4LL;
    for (const auto& collection : collections) {
        if (collection.at("id") == preferred) {
            return preferred;
        }
    }
    if (!collections.empty()) {
        return collections.at(0).at("id").get<long long>();
    }
    return -1;
}

long long collection_count(const Json& collections, long long collection_id,
                           Database& database) {
    for (const auto& collection : collections) {
        if (collection.at("id") == collection_id) {
            return collection.value("count", 0LL);
        }
    }
    return collection_id == -1 ? database.count("") : 0;
}

}  // namespace

BridgeDispatcher::Json hidden_collections(Database& database,
                                          SettingsStore& settings) {
    Json result = Json::array();
    const auto config = settings.get();
    for (const auto [id, key, name] : {
             std::tuple{-3LL, "recent", "最近使用"},
             std::tuple{-1LL, "all", "全部"},
             std::tuple{-4LL, "static", "普通表情"},
             std::tuple{-5LL, "animated", "动图"}}) {
        if (system_collection_hidden(config, key)) {
            result.push_back({{"id", id}, {"name", name}, {"kind", "system"}});
        }
    }
    for (const auto& row : database.collections()) {
        if (row.at("parent_id").is_null() && row.value("is_hidden", 0) != 0) {
            result.push_back(row);
        }
    }
    return result;
}

BridgeDispatcher::Json set_collection_hidden(Database& database,
                                              SettingsStore& settings,
                                              long long collection_id,
                                              bool hidden) {
    try {
        if (const auto key = system_collection_key(collection_id)) {
            auto values = settings.get().value("hidden_system_collections",
                                               Json::array());
            Json next = Json::array();
            for (const auto& item : values) {
                if (!item.is_string() || item.get<std::string>() != *key) {
                    next.push_back(item);
                }
            }
            if (hidden) {
                next.push_back(*key);
            }
            settings.update({{"hidden_system_collections", next}});
        } else if (collection_id > 0 &&
                   !database.collection(collection_id).is_null()) {
            database.set_collection_hidden(collection_id, hidden);
        } else {
            throw std::invalid_argument("invalid_collection");
        }
        return Json{{"ok", true}};
    } catch (const std::exception& error) {
        return Json{{"ok", false}, {"error", error.what()}};
    }
}

void bind_data_api(BridgeDispatcher& bridge, Database& database,
                   SettingsStore& settings, const DataApiPaths& paths,
                   const DataApiCallbacks& callbacks) {
    bridge.bind("search_memes", [&database, &settings](const Json& args) {
        return search_result(database, settings, args);
    });
    bridge.bind("list_memes_for_grouping",
                [&database, &settings](const Json& args) {
                    require_size(args, 3, "list_memes_for_grouping");
                    const auto keyword = args.at(0).get<std::string>();
                    const auto offset = args.at(1).get<int>();
                    const auto limit = args.at(2).get<int>();
                    if (offset < 0 || limit < 1 || limit > 100) {
                        throw std::invalid_argument("invalid_page");
                    }
                    return Json{
                        {"items", format_memes(
                                      database,
                                      database.search(keyword, {}, std::nullopt,
                                                      false, std::nullopt, offset,
                                                      limit),
                                      settings.get().value("auto_play_gif", true))},
                        {"total", database.count(keyword)}};
                });
    bridge.bind("get_tags", [&database](const Json& args) {
        require_size(args, 0, "get_tags");
        return Json(database.all_tags());
    });
    bridge.bind("get_init_data", [&database, &settings](const Json& args) {
        require_size(args, 0, "get_init_data");
        constexpr int page_size = 60;
        const auto config = settings.get();
        const auto collections = visible_collections(database, settings);
        const auto active_collection_id =
            initial_collection_id(collections, config);
        const auto items = search_result(
            database, settings,
            Json::array({"", Json::array(), active_collection_id, 0, page_size}));
        const auto total =
            collection_count(collections, active_collection_id, database);
        return Json{{"active_collection_id", active_collection_id},
                    {"items", items},
                    {"memes", items},
                    {"has_more", total > static_cast<long long>(items.size())},
                    {"tags", database.all_tags()},
                    {"collections", collections}};
    });
    bridge.bind("toggle_favorite", [&database](const Json& args) {
        require_size(args, 1, "toggle_favorite");
        return Json(database.toggle_favorite(args.at(0).get<long long>()));
    });
    bridge.bind("is_favorite", [&database](const Json& args) {
        require_size(args, 1, "is_favorite");
        return Json(database.is_favorite(args.at(0).get<long long>()));
    });
    bridge.bind("rename_meme", [&database, &paths](const Json& args) {
        require_size(args, 2, "rename_meme");
        const auto name = args.at(1).get<std::string>();
        if (name.empty()) {
            return Json(false);
        }
        try {
            database.update_meme(args.at(0).get<long long>(),
                                 {{"original_name", name}});
            build_manifest(database, paths.cache, paths.manifest);
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("get_meme_suggestion_semantics",
                [&database](const Json& args) {
                    require_size(args, 1,
                                 "get_meme_suggestion_semantics");
                    const auto meme_id = args.at(0).get<long long>();
                    if (meme_id <= 0 || database.get_by_id(meme_id).is_null()) {
                        return Json{{"ok", false},
                                    {"error", "meme_not_found"}};
                    }
                    for (const auto& item : database.suggestion_overrides()) {
                        if (item.meme_id == meme_id) {
                            return Json{{"ok", true},
                                        {"meme_id", meme_id},
                                        {"disabled", item.disabled},
                                        {"trigger_phrases",
                                         item.trigger_phrases},
                                        {"contexts", item.contexts},
                                        {"excluded_phrases",
                                         item.excluded_phrases}};
                        }
                    }
                    return Json{{"ok", true},
                                {"meme_id", meme_id},
                                {"disabled", false},
                                {"trigger_phrases", Json::array()},
                                {"contexts", Json::array()},
                                {"excluded_phrases", Json::array()}};
                });
    bridge.bind("save_meme_suggestion_semantics",
                [&database, &paths, callbacks](const Json& args) {
                    require_size(args, 5,
                                 "save_meme_suggestion_semantics");
                    const auto meme_id = args.at(0).get<long long>();
                    if (meme_id <= 0 || database.get_by_id(meme_id).is_null()) {
                        return Json{{"ok", false},
                                    {"error", "meme_not_found"}};
                    }
                    if (!args.at(1).is_boolean()) {
                        throw std::invalid_argument(
                            "disabled must be a boolean");
                    }
                    const auto trigger_phrases = string_list(args.at(2));
                    const auto contexts = string_list(args.at(3));
                    const auto excluded_phrases = string_list(args.at(4));
                    database.set_suggestion_override(
                        meme_id, args.at(1).get<bool>(), trigger_phrases,
                        excluded_phrases, contexts);
                    build_manifest(database, paths.cache, paths.manifest);
                    if (callbacks.suggestion_metadata_changed) {
                        callbacks.suggestion_metadata_changed();
                    }
                    return Json{{"ok", true}};
                });
    bridge.bind("delete_meme", [&database, &paths, callbacks](const Json& args) {
        require_size(args, 1, "delete_meme");
        const auto id = args.at(0).get<long long>();
        const auto row = database.get_by_id(id);
        if (row.is_null()) {
            return Json(false);
        }
        std::error_code error;
        std::filesystem::remove(paths.cache /
                                    row.at("filename").get<std::string>(),
                                error);
        if (std::filesystem::exists(paths.thumbnails)) {
            const auto prefix = std::to_string(id) + "_";
            for (const auto& entry :
                 std::filesystem::directory_iterator(paths.thumbnails)) {
                if (entry.is_regular_file() &&
                    entry.path().filename().string().starts_with(prefix) &&
                    entry.path().extension() == ".png") {
                    std::filesystem::remove(entry.path(), error);
                }
            }
        }
        database.delete_meme(id);
        if (callbacks.meme_deleted) {
            callbacks.meme_deleted(id);
        }
        build_manifest(database, paths.cache, paths.manifest);
        return Json(true);
    });
    bridge.bind("get_collections", [&database, &settings](const Json& args) {
        require_size(args, 0, "get_collections");
        return visible_collections(database, settings);
    });
    bridge.bind("get_sortable_memes",
                [&database, &settings](const Json& args) {
                    require_size(args, 1, "get_sortable_memes");
                    const auto collection_id = args.at(0).get<long long>();
                    const auto auto_play_gif =
                        settings.get().value("auto_play_gif", true);
                    if (collection_id == -1) {
                        return format_memes(
                            database,
                            database.search("", {}, std::nullopt, false,
                                            std::nullopt, 0, -1),
                            auto_play_gif);
                    }
                    if (collection_id == -4) {
                        return format_memes(database,
                                            database.system_memes(false),
                                            auto_play_gif);
                    }
                    if (collection_id == -5) {
                        return format_memes(database,
                                            database.system_memes(true),
                                            auto_play_gif);
                    }
                    const auto collection = database.collection(collection_id);
                    if (collection.is_null() ||
                        !collection.at("parent_id").is_null()) {
                        throw std::invalid_argument(
                            "invalid_sortable_collection");
                    }
                    return format_memes(
                        database,
                        database.search("", {}, collection_id, false,
                                        std::nullopt, 0, -1),
                        auto_play_gif);
                });
    bridge.bind("add_to_collection", [&database](const Json& args) {
        require_size(args, 2, "add_to_collection");
        const auto name = args.at(1).get<std::string>();
        long long id = 0;
        const auto source_key = source_key_for_name(name);
        if (source_key) {
            const auto kind = *source_key == "quick_collect"
                                  ? "quick_collect_source"
                              : source_key->starts_with("wechat:")
                                  ? "wechat_source"
                                  : "qqnt_source";
            id = database.get_or_create_source_collection(name, kind,
                                                          *source_key);
        } else {
            id = database.create_collection(name);
        }
        database.add_to_collection(args.at(0).get<long long>(), id);
        return Json(true);
    });
    bridge.bind("create_collection_with_memes",
                [&database, &paths](const Json& args) {
                    require_size(args, 2, "create_collection_with_memes");
                    try {
                        const auto id = database.create_collection_with_memes(
                            args.at(0).get<std::string>(), id_list(args.at(1)));
                        build_manifest(database, paths.cache, paths.manifest);
                        return Json{{"ok", true}, {"id", id}};
                    } catch (const std::exception& error) {
                        return Json{{"ok", false}, {"error", error.what()}};
                    }
                });
    bridge.bind("get_meme_collections", [&database](const Json& args) {
        require_size(args, 1, "get_meme_collections");
        Json result = Json::array();
        for (const auto& item :
             database.meme_collections(args.at(0).get<long long>())) {
            if (item.at("parent_id").is_null() &&
                item.value("kind", std::string("user")) == "user") {
                result.push_back(item);
            }
        }
        return result;
    });
    bridge.bind("move_meme_to_collection",
                [&database, &paths](const Json& args) {
                    require_size(args, 3, "move_meme_to_collection");
                    try {
                        const auto source_id = args.at(1).get<long long>();
                        const auto target_id = args.at(2).get<long long>();
                        if (!movable_collection(database, source_id) ||
                            !movable_collection(database, target_id)) {
                            throw std::invalid_argument(
                                "invalid_collection_move");
                        }
                        database.move_meme_to_collection(
                            args.at(0).get<long long>(),
                            source_id, target_id);
                        build_manifest(database, paths.cache, paths.manifest);
                        return Json{{"ok", true}};
                    } catch (const std::exception& error) {
                        return Json{{"ok", false}, {"error", error.what()}};
                    }
                });
    bridge.bind("add_to_existing_collection", [&database](const Json& args) {
        require_size(args, 2, "add_to_existing_collection");
        try {
            database.add_to_collection(args.at(0).get<long long>(),
                                       args.at(1).get<long long>());
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("copy_meme_to_collection", [&database, &paths](const Json& args) {
        require_size(args, 2, "copy_meme_to_collection");
        try {
            const auto target = database.collection(args.at(1).get<long long>());
            if (target.is_null() || !target.at("parent_id").is_null() ||
                target.value("kind", std::string("user")) != "user") {
                throw std::invalid_argument("invalid_collection_copy");
            }
            database.add_to_collection(args.at(0).get<long long>(),
                                       target.at("id").get<long long>());
            build_manifest(database, paths.cache, paths.manifest);
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("reorder_memes", [&database](const Json& args) {
        require_size(args, 1, "reorder_memes");
        try {
            database.reorder_memes(id_list(args.at(0)));
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("reorder_system_memes", [&database](const Json& args) {
        require_size(args, 2, "reorder_system_memes");
        try {
            const auto collection_id = args.at(0).get<long long>();
            if (collection_id != -4 && collection_id != -5) {
                throw std::invalid_argument("invalid_system_collection");
            }
            database.reorder_system_memes(collection_id == -5,
                                          id_list(args.at(1)));
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("reorder_collections", [&database](const Json& args) {
        require_size(args, 1, "reorder_collections");
        try {
            database.reorder_collections(id_list(args.at(0)));
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("reorder_collection_members", [&database, &paths](const Json& args) {
        require_size(args, 2, "reorder_collection_members");
        try {
            const auto collection = database.collection(args.at(0).get<long long>());
            if (collection.is_null() || !collection.at("parent_id").is_null()) {
                throw std::invalid_argument("invalid_collection_sort");
            }
            database.reorder_collection_members(
                args.at(0).get<long long>(), id_list(args.at(1)));
            build_manifest(database, paths.cache, paths.manifest);
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("rename_collection", [&database, &paths](const Json& args) {
        require_size(args, 2, "rename_collection");
        try {
            database.rename_collection(args.at(0).get<long long>(),
                                       args.at(1).get<std::string>());
            build_manifest(database, paths.cache, paths.manifest);
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("set_collection_hidden", [&database, &settings](const Json& args) {
        require_size(args, 2, "set_collection_hidden");
        return set_collection_hidden(database, settings,
                                     args.at(0).get<long long>(),
                                     args.at(1).get<bool>());
    });
    bridge.bind("get_hidden_collections", [&database, &settings](const Json& args) {
        require_size(args, 0, "get_hidden_collections");
        Json result = Json::array();
        const auto config = settings.get();
        for (const auto [id, key, name] : {
                 std::tuple{-3LL, "recent", "最近使用"},
                 std::tuple{-1LL, "all", "全部"},
                 std::tuple{-4LL, "static", "普通表情"},
                 std::tuple{-5LL, "animated", "动图"}}) {
            if (system_collection_hidden(config, key)) {
                result.push_back({{"id", id}, {"name", name}, {"kind", "system"}});
            }
        }
        for (const auto& row : database.collections()) {
            if (row.at("parent_id").is_null() && row.value("is_hidden", 0) != 0) {
                result.push_back(row);
            }
        }
        return result;
    });
    bridge.bind("delete_collection", [&database, &paths](const Json& args) {
        require_size(args, 1, "delete_collection");
        try {
            const auto id = args.at(0).get<long long>();
            if (id <= 0 || database.collection(id).is_null()) {
                throw std::invalid_argument("invalid_collection");
            }
            database.delete_collection(id);
            build_manifest(database, paths.cache, paths.manifest);
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("record_meme_use", [&database](const Json& args) {
        require_size(args, 1, "record_meme_use");
        try {
            database.record_use(args.at(0).get<long long>());
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("remove_from_recent", [&database](const Json& args) {
        require_size(args, 1, "remove_from_recent");
        try {
            database.remove_from_recent(args.at(0).get<long long>());
            return Json(true);
        } catch (...) {
            return Json(false);
        }
    });
    bridge.bind("remove_from_collection", [&database, &paths](const Json& args) {
        require_size(args, 2, "remove_from_collection");
        try {
            const auto collection = database.collection(args.at(1).get<long long>());
            if (collection.is_null() || !collection.at("parent_id").is_null()) {
                throw std::invalid_argument("invalid_collection_remove");
            }
            database.remove_from_collection(args.at(0).get<long long>(),
                                            args.at(1).get<long long>());
            build_manifest(database, paths.cache, paths.manifest);
            return Json{{"ok", true}};
        } catch (const std::exception& error) {
            return Json{{"ok", false}, {"error", error.what()}};
        }
    });
    bridge.bind("rescan_cache", [&database, &paths](const Json& args) {
        require_size(args, 0, "rescan_cache");
        rescan_cache(database, paths.cache);
        build_manifest(database, paths.cache, paths.manifest);
        return Json(true);
    });
}

}  // namespace ohmymeme
