#include "ohmymeme/bridge_dispatcher.h"
#include "ohmymeme/data_api.h"
#include "ohmymeme/database.h"
#include "ohmymeme/settings_api.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

nlohmann::json call(ohmymeme::BridgeDispatcher& bridge, std::string method,
                    nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(nlohmann::json{
        {"id", 1}, {"method", std::move(method)}, {"args", std::move(args)}}
                                                     .dump()));
}

const nlohmann::json* find_collection(const nlohmann::json& rows,
                                      long long id) {
    for (const auto& row : rows) {
        if (row.at("id") == id) {
            return &row;
        }
    }
    return nullptr;
}

std::vector<long long> ids(const nlohmann::json& rows) {
    std::vector<long long> result;
    for (const auto& row : rows) {
        result.push_back(row.at("id").get<long long>());
    }
    return result;
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-collection-management-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / "cache");
    std::filesystem::create_directories(root / "thumbnails");

    ohmymeme::Database database(root / "memes.db");
    ohmymeme::SettingsStore settings(root / "config.json");
    const auto columns = database.column_names("collections");
    if (!columns.contains("kind") || !columns.contains("source_key") ||
        !columns.contains("is_hidden") ||
        !database.index_names().contains("idx_collections_source_key")) {
        return 1;
    }
    if (settings.get().value("hidden_system_collections",
                             nlohmann::json::array()) !=
        nlohmann::json::array()) {
        return 2;
    }

    const auto first = database.add_meme("a.png", "aaaa");
    const auto second = database.add_meme("b.png", "bbbb");
    std::ofstream(root / "cache" / "a.png", std::ios::binary) << "a";
    std::ofstream(root / "cache" / "b.png", std::ios::binary) << "b";

    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::DataApiPaths paths{root / "cache", root / "thumbnails",
                                 root / "meme-index.json"};
    ohmymeme::bind_data_api(bridge, database, settings, paths);

    const auto user = call(bridge, "create_collection_with_memes",
                           {"User Group", nlohmann::json::array({first, second})})
                          .at("result");
    if (!user.at("ok")) {
        return 3;
    }
    const auto user_id = user.at("id").get<long long>();
    if (call(bridge, "add_to_collection", {first, "QQ收藏 - 123456"})
            .at("result") != true) {
        return 4;
    }

    settings.update({{"grouping_mode", "manual"}});
    auto collections = call(bridge, "get_collections").at("result");
    const auto* user_row = find_collection(collections, user_id);
    const nlohmann::json* source_row = nullptr;
    for (const auto& row : collections) {
        if (row.contains("source_key") && row.at("source_key").is_string() &&
            row.at("source_key") == "qqnt:123456") {
            source_row = &row;
        }
    }
    if (user_row == nullptr || source_row == nullptr ||
        user_row->at("kind") != "user" || !user_row->at("can_rename") ||
        !user_row->at("can_move_members") ||
        source_row->at("kind") != "qqnt_source" ||
        !source_row->at("can_delete") || source_row->at("can_move_members")) {
        return 5;
    }
    const auto source_id = source_row->at("id").get<long long>();

    const auto hidden =
        call(bridge, "set_collection_hidden", {-1, true}).at("result");
    if (!hidden.at("ok") ||
        find_collection(call(bridge, "get_collections").at("result"), -1) !=
            nullptr ||
        call(bridge, "get_hidden_collections").at("result").empty()) {
        return 6;
    }
    if (!call(bridge, "set_collection_hidden", {-1, false})
             .at("result")
             .at("ok")) {
        return 7;
    }

    const auto renamed =
        call(bridge, "rename_collection", {source_id, "我的 QQ 来源"})
            .at("result");
    const auto renamed_rows = database.collections();
    const auto renamed_it = std::find_if(
        renamed_rows.begin(), renamed_rows.end(), [source_id](const auto& row) {
            return row.at("id") == source_id;
        });
    if (!renamed.at("ok") || renamed_it == renamed_rows.end() ||
        renamed_it->at("name") != "我的 QQ 来源" ||
        renamed_it->at("source_key") != "qqnt:123456") {
        return 8;
    }

    const auto copy =
        call(bridge, "copy_meme_to_collection", {second, user_id}).at("result");
    if (!copy.at("ok") || database.search("", {}, user_id).size() != 2) {
        return 9;
    }
    const auto invalid_source_move =
        call(bridge, "move_meme_to_collection", {first, source_id, user_id})
            .at("result");
    if (invalid_source_move.at("ok")) {
        return 10;
    }

    const auto removed =
        call(bridge, "remove_from_collection", {first, source_id}).at("result");
    if (!removed.at("ok") || !database.search("", {}, source_id).empty() ||
        database.get_by_id(first).is_null()) {
        return 11;
    }

    if (!call(bridge, "reorder_collection_members",
              {user_id, nlohmann::json::array({second, first})})
             .at("result")
             .at("ok") ||
        ids(database.search("", {}, user_id)) !=
            std::vector<long long>{second, first}) {
        return 12;
    }
    {
        std::ifstream input(root / "meme-index.json", std::ios::binary);
        const auto manifest = nlohmann::json::parse(input);
        const auto& filenames = manifest.at("collections").at(0).at("filenames");
        if (filenames != nlohmann::json::array({"b.png", "a.png"})) {
            return 16;
        }
    }

    if (!call(bridge, "delete_collection", {source_id})
             .at("result")
             .at("ok") ||
        database.get_by_id(first).is_null()) {
        return 13;
    }
    if (call(bridge, "add_to_collection", {first, "QQ收藏 - 123456"})
            .at("result") != true) {
        return 14;
    }
    bool recreated = false;
    for (const auto& row : database.collections()) {
        if (row.contains("source_key") && row.at("source_key").is_string() &&
            row.at("source_key") == "qqnt:123456" &&
            row.at("name") == "QQ收藏 - 123456") {
            recreated = true;
        }
    }
    if (!recreated) {
        return 15;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
