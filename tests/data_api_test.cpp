#include "ohmymeme/data_api.h"

#include "ohmymeme/bridge_dispatcher.h"
#include "ohmymeme/database.h"
#include "ohmymeme/settings_api.h"

#include <sqlite3.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

nlohmann::json call(ohmymeme::BridgeDispatcher& bridge, std::string method,
                    nlohmann::json args = nlohmann::json::array()) {
    const nlohmann::json request = {{"id", 1},
                                    {"method", std::move(method)},
                                    {"args", std::move(args)}};
    return nlohmann::json::parse(bridge.dispatch(request.dump()));
}

std::vector<long long> ids(const nlohmann::json& rows) {
    std::vector<long long> result;
    for (const auto& row : rows) {
        result.push_back(row.at("id").get<long long>());
    }
    return result;
}

bool insert_static_memes(const std::filesystem::path& path, int count) {
    sqlite3* connection = nullptr;
    if (sqlite3_open(path.string().c_str(), &connection) != SQLITE_OK) {
        return false;
    }
    sqlite3_stmt* statement = nullptr;
    const char* sql =
        "INSERT INTO memes(filename,file_hash,is_animated) VALUES(?,?,0)";
    bool ok = sqlite3_exec(connection, "BEGIN IMMEDIATE", nullptr, nullptr,
                           nullptr) == SQLITE_OK &&
              sqlite3_prepare_v2(connection, sql, -1, &statement, nullptr) ==
                  SQLITE_OK;
    for (int index = 0; ok && index < count; ++index) {
        const auto filename = "bulk-" + std::to_string(index) + ".png";
        const auto hash = "bulk-" + std::to_string(index);
        sqlite3_bind_text(statement, 1, filename.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, hash.c_str(), -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_reset(statement);
        sqlite3_clear_bindings(statement);
    }
    sqlite3_finalize(statement);
    if (ok) {
        ok = sqlite3_exec(connection, "COMMIT", nullptr, nullptr, nullptr) ==
             SQLITE_OK;
    } else {
        sqlite3_exec(connection, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    sqlite3_close(connection);
    return ok;
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-data-api-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / "cache");
    std::filesystem::create_directories(root / "thumbnails");
    ohmymeme::Database database(root / "memes.db");
    ohmymeme::SettingsStore settings(root / "config.json");
    const auto first = database.add_meme("a.png", "aaaa", 4, 3, 77,
                                         "image/png", "", {"cat"},
                                         std::nullopt, 0, false);
    const auto second = database.add_meme("b.gif", "bbbb", 3, 2, 111,
                                          "image/gif", "Beta", {"cat"},
                                          std::nullopt, 1, true);
    std::ofstream(root / "cache" / "a.png", std::ios::binary) << "a";
    std::ofstream(root / "cache" / "b.gif", std::ios::binary) << "b";

    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::DataApiPaths paths{root / "cache", root / "thumbnails",
                                 root / "meme-index.json"};
    long long deleted_embedding = 0;
    ohmymeme::DataApiCallbacks callbacks;
    int suggestion_metadata_changes = 0;
    callbacks.suggestion_metadata_changed = [&] {
        ++suggestion_metadata_changes;
    };
    callbacks.meme_deleted = [&](long long id) { deleted_embedding = id; };
    ohmymeme::bind_data_api(bridge, database, settings, paths, callbacks);

    auto rows = call(bridge, "search_memes", {"", nlohmann::json::array(), nullptr})
                    .at("result");
    if (rows.size() != 2 || rows.at(0).at("name") != "a" ||
        rows.at(1).at("is_gif") != true ||
        rows.at(1).at("is_animated") != true ||
        rows.at(1).at("from_stego") != 1) {
        return 1;
    }
    if (call(bridge, "get_tags").at("result") !=
        nlohmann::json::array({"cat"})) {
        return 2;
    }
    if (call(bridge, "toggle_favorite", {first}).at("result") != true ||
        call(bridge, "is_favorite", {first}).at("result") != true ||
        call(bridge, "search_memes", {"", nlohmann::json::array(), -2})
                .at("result")
                .size() != 1) {
        return 3;
    }
    if (call(bridge, "rename_meme", {first, "Alpha"}).at("result") != true ||
        database.get_by_id(first).at("original_name") != "Alpha") {
        return 4;
    }

    const auto initial_semantics =
        call(bridge, "get_meme_suggestion_semantics", {first}).at("result");
    if (!initial_semantics.at("ok") || initial_semantics.at("disabled") ||
        !initial_semantics.at("trigger_phrases").empty() ||
        !initial_semantics.at("contexts").empty() ||
        !initial_semantics.at("excluded_phrases").empty()) {
        return 28;
    }
    const auto saved_semantics = call(
        bridge, "save_meme_suggestion_semantics",
        {first, false, nlohmann::json::array({"人工触发", "阴阳一下"}),
         nlohmann::json::array({"看到离谱发言"}),
         nlohmann::json::array({"严肃通知"})});
    const auto persisted_semantics =
        call(bridge, "get_meme_suggestion_semantics", {first}).at("result");
    if (!saved_semantics.at("result").at("ok") ||
        persisted_semantics.at("trigger_phrases").size() != 2 ||
        persisted_semantics.at("contexts").at(0) != "看到离谱发言" ||
        persisted_semantics.at("excluded_phrases").at(0) != "严肃通知" ||
        suggestion_metadata_changes != 1) {
        return 29;
    }
    const auto semantic_manifest = nlohmann::json::parse(
        std::ifstream(root / "meme-index.json", std::ios::binary));
    const auto semantic_entry = std::find_if(
        semantic_manifest.at("memes").begin(),
        semantic_manifest.at("memes").end(), [first](const auto& meme) {
            return meme.at("filename") == "a.png";
        });
    if (semantic_entry == semantic_manifest.at("memes").end() ||
        !semantic_entry->contains("suggestion_override")) {
        return 30;
    }

    if (call(bridge, "add_to_collection", {first, "Examples"}).at("result") !=
        true) {
        return 5;
    }
    const auto collection_id = database.collections().at(0).at("id");
    const auto child_id = database.create_collection("Legacy child", collection_id);
    database.add_to_collection(second, child_id);
    const auto quick_id = database.create_collection("快捷收藏");
    database.add_to_collection(second, quick_id);
    const auto wechat_id = database.get_or_create_source_collection(
        "微信收藏 - wxid_test", "wechat_source", "wechat:wxid_test");
    database.add_to_collection(first, wechat_id);
    const auto all_rows =
        call(bridge, "search_memes", {"", nlohmann::json::array(), -1})
            .at("result");
    if (all_rows.size() != 2) {
        return 6;
    }
    const auto automatic = call(bridge, "get_collections").at("result");
    if (automatic.size() != 3 || automatic.at(0).at("id") != -4 ||
        automatic.at(1).at("id") != -5 ||
        !automatic.at(0).at("can_sort") ||
        !automatic.at(1).at("can_sort") ||
        automatic.at(2).at("id") != collection_id ||
        automatic.at(2).at("count") != 1 ||
        automatic.at(2).contains("children")) {
        return 7;
    }
    settings.update({{"grouping_mode", "manual"}});
    const auto manual = call(bridge, "get_collections").at("result");
    if (manual.size() != 4 || manual.at(0).at("id") != -1 ||
        !manual.at(0).at("can_sort") ||
        manual.at(0).at("count") != 2 || manual.at(1).at("id") != wechat_id ||
        manual.at(2).at("id") != quick_id ||
        manual.at(3).at("id") != collection_id) {
        return 8;
    }

    const auto listed =
        call(bridge, "list_memes_for_grouping", {"Beta", 0, 1}).at("result");
    if (listed.at("total") != 1 || listed.at("items").size() != 1 ||
        listed.at("items").at(0).at("id") != second) {
        return 9;
    }
    const auto created =
        call(bridge, "create_collection_with_memes",
             {"Batch", nlohmann::json::array({first, second})})
            .at("result");
    if (!created.at("ok") || !std::filesystem::exists(paths.manifest)) {
        return 10;
    }
    const auto batch_id = created.at("id").get<long long>();
    const auto duplicate =
        call(bridge, "create_collection_with_memes",
             {"batch", nlohmann::json::array({first})})
            .at("result");
    if (duplicate.at("ok") || duplicate.at("error") != "collection_exists") {
        return 11;
    }
    const auto memberships =
        call(bridge, "get_meme_collections", {first}).at("result");
    if (memberships.size() != 2 || memberships.at(0).at("id") != collection_id ||
        memberships.at(1).at("id") != batch_id) {
        return 12;
    }
    const auto invalid_child_move =
        call(bridge, "move_meme_to_collection", {first, batch_id, child_id})
            .at("result");
    const auto invalid_source_move =
        call(bridge, "move_meme_to_collection", {second, quick_id, batch_id})
            .at("result");
    const auto other_id = database.create_collection("Other");
    const auto moved =
        call(bridge, "move_meme_to_collection", {first, batch_id, other_id})
            .at("result");
    if (invalid_child_move.at("ok") || invalid_source_move.at("ok") ||
        !moved.at("ok") ||
        database.search("", {}, batch_id).size() != 1 ||
        database.search("", {}, batch_id).at(0).at("id") != second ||
        database.search("", {}, other_id).size() != 1) {
        return 13;
    }

    if (!call(bridge, "get_collections").at("result").empty() &&
        call(bridge, "get_collections").at("result").at(0).at("id") == -3) {
        return 14;
    }
    if (call(bridge, "record_meme_use", {second}).at("result") != true ||
        call(bridge, "search_memes", {"", nlohmann::json::array(), -3})
                .at("result")
                .at(0)
                .at("id") != second) {
        return 15;
    }
    const auto manual_with_recent =
        call(bridge, "get_collections").at("result");
    if (manual_with_recent.size() != 7 ||
        manual_with_recent.at(0).at("id") != -3 ||
        manual_with_recent.at(1).at("id") != -1 ||
        call(bridge, "remove_from_recent", {second}).at("result") != true) {
        return 16;
    }

    const auto init = call(bridge, "get_init_data").at("result");
    if (init.at("active_collection_id") != -1 ||
        init.at("items").size() != 2 || init.at("memes") != init.at("items") ||
        init.at("has_more") != false || init.at("tags").size() != 1 ||
        init.at("collections").size() != 6) {
        return 17;
    }

    if (call(bridge, "delete_meme", {first}).at("result") != true ||
        std::filesystem::exists(root / "cache" / "a.png") ||
        !database.get_by_id(first).is_null() || deleted_embedding != first) {
        return 18;
    }
    if (call(bridge, "search_memes", {"", "bad"}).at("ok") != false) {
        return 19;
    }
    if (call(bridge, "add_to_existing_collection", {second, 999999})
            .at("result") != false ||
        call(bridge, "record_meme_use", {999999}).at("result") != false) {
        return 20;
    }

    const auto static_first = database.add_meme(
        "sort-a.png", "sort-a", 1, 1, 1, "image/png", "", {},
        std::nullopt, 0, false);
    const auto static_second = database.add_meme(
        "sort-b.png", "sort-b", 1, 1, 1, "image/png", "", {},
        std::nullopt, 0, false);
    const auto sortable_all =
        call(bridge, "get_sortable_memes", {-1}).at("result");
    const auto sortable_static =
        call(bridge, "get_sortable_memes", {-4}).at("result");
    const auto sortable_animated =
        call(bridge, "get_sortable_memes", {-5}).at("result");
    const auto direct_real = database.search(
        "", {}, collection_id.get<long long>(), false, std::nullopt, 0, -1);
    const auto direct_collection =
        database.collection(collection_id.get<long long>());
    const auto sortable_real = call(
        bridge, "get_sortable_memes",
        nlohmann::json::array({collection_id.get<long long>()}))
                                   .at("result");
    if (sortable_all.size() != 3 ||
        ids(sortable_static) !=
            std::vector<long long>{static_first, static_second} ||
        ids(sortable_animated) != std::vector<long long>{second} ||
        direct_collection.is_null() || !direct_real.empty() ||
        !sortable_real.empty()) {
        return 21;
    }

    const std::vector<long long> reversed_static_ids = {static_second,
                                                        static_first};
    const auto static_reorder =
        call(bridge, "reorder_system_memes", {-4, reversed_static_ids});
    const auto browsable_reordered_static =
        call(bridge, "search_memes",
             {"", nlohmann::json::array(), -4, 0, 200})
            .at("result");
    const auto browsable_animated =
        call(bridge, "search_memes",
             {"", nlohmann::json::array(), -5, 0, 200})
            .at("result");
    if (!static_reorder.at("result").at("ok") ||
        ids(call(bridge, "get_sortable_memes", {-4}).at("result")) !=
            reversed_static_ids ||
        ids(browsable_reordered_static) != reversed_static_ids ||
        ids(call(bridge, "get_sortable_memes", {-5}).at("result")) !=
            std::vector<long long>{second} ||
        ids(browsable_animated) != std::vector<long long>{second}) {
        return 22;
    }
    const auto duplicate_system_order =
        call(bridge, "reorder_system_memes",
             {-4, nlohmann::json::array({static_first, static_first})});
    const auto wrong_type_order = call(
        bridge, "reorder_system_memes",
        {-4, nlohmann::json::array({second})});
    const auto invalid_system = call(
        bridge, "reorder_system_memes",
        {-3, nlohmann::json::array({second})});
    if (duplicate_system_order.at("result").at("ok") ||
        wrong_type_order.at("result").at("ok") ||
        invalid_system.at("result").at("ok") ||
        ids(call(bridge, "get_sortable_memes", {-4}).at("result")) !=
            reversed_static_ids) {
        return 23;
    }

    if (!insert_static_memes(root / "memes.db", 201)) {
        return 24;
    }
    const auto browsable_static_first = call(
        bridge, "search_memes",
        {"", nlohmann::json::array(), -4, 0, 200})
                                            .at("result");
    const auto browsable_static_second = call(
        bridge, "search_memes",
        {"", nlohmann::json::array(), -4, 200, 200})
                                             .at("result");
    auto paged_static_ids = ids(browsable_static_first);
    const auto second_page_ids = ids(browsable_static_second);
    paged_static_ids.insert(paged_static_ids.end(), second_page_ids.begin(),
                            second_page_ids.end());
    if (browsable_static_first.size() != 200 ||
        browsable_static_second.size() != 3 ||
        std::set<long long>(paged_static_ids.begin(), paged_static_ids.end())
                .size() != 203) {
        return 26;
    }
    const auto complete_static =
        call(bridge, "get_sortable_memes", {-4}).at("result");
    if (complete_static.size() != 203 ||
        complete_static.at(0).at("id") != static_second ||
        complete_static.at(1).at("id") != static_first) {
        return 25;
    }

    const auto paging_source_id = database.get_or_create_source_collection(
        "QQ收藏 - paging", "qqnt_source", "qq:paging");
    for (const auto meme_id : ids(complete_static)) {
        database.add_to_collection(meme_id, paging_source_id);
        database.record_use(meme_id);
    }
    const auto source_first = database.search("", {}, paging_source_id, false,
                                              std::nullopt, 0, 200);
    const auto source_second = database.search("", {}, paging_source_id, false,
                                               std::nullopt, 200, 200);
    auto source_ids = ids(source_first);
    const auto source_tail = ids(source_second);
    source_ids.insert(source_ids.end(), source_tail.begin(), source_tail.end());
    const auto recent_first = database.recent(200, 0);
    const auto recent_second = database.recent(200, 200);
    auto recent_ids = ids(recent_first);
    const auto recent_tail = ids(recent_second);
    recent_ids.insert(recent_ids.end(), recent_tail.begin(), recent_tail.end());
    if (source_first.size() != 200 || source_second.size() != 3 ||
        std::set<long long>(source_ids.begin(), source_ids.end()).size() != 203 ||
        recent_first.size() != 200 || recent_second.size() != 3 ||
        std::set<long long>(recent_ids.begin(), recent_ids.end()).size() != 203) {
        return 27;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
