#include "ohmymeme/database.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

std::filesystem::path test_root() {
    return std::filesystem::temp_directory_path() /
           "ohmymeme-native-database-behavior-test";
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
    const auto root = test_root();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    ohmymeme::Database database(root / "memes.db");

    const auto first = database.add_meme(
        "a.png", "aaaa", 4, 3, 77, "image/png", "Alpha",
        {"cat", "white"}, std::nullopt, 0, false);
    const auto second = database.add_meme(
        "b.gif", "bbbb", 3, 2, 111, "image/gif", "Beta",
        {"cat", "animated"}, std::nullopt, 0, true);
    const auto third = database.add_meme(
        "c.webp", "cccc", 3, 2, 140, "image/webp", "Gamma",
        {"animated"}, std::nullopt, 1, true);
    const auto hidden = database.add_meme(
        "carrier.gif", "dddd", 3, 2, 90, "image/gif", "Carrier", {},
        std::string("aaaa"), 0, true);

    database.reorder_memes({third, first, second, hidden});
    if (ids(database.search()) != std::vector<long long>{third, first, second}) {
        return 1;
    }
    if (ids(database.search("alp")) != std::vector<long long>{first}) {
        return 2;
    }
    if (ids(database.search("", {"cat", "white"})) !=
        std::vector<long long>{first}) {
        return 3;
    }
    if (ids(database.search("", {}, std::nullopt, false, true)) !=
        std::vector<long long>{third, second}) {
        return 4;
    }
    if (database.count("", std::nullopt, false, false) != 1 ||
        database.get_by_hash("dddd").at("id") != hidden ||
        database.get_by_stego_of("aaaa").at("id") != hidden ||
        database.get_by_filename("a.png").at("id") != first) {
        return 5;
    }

    if (!database.toggle_favorite(first) || !database.is_favorite(first) ||
        ids(database.search("", {}, std::nullopt, true)) !=
            std::vector<long long>{first} ||
        database.toggle_favorite(first)) {
        return 6;
    }
    if (!database.toggle_favorite(second) ||
        database.favorite_ids() != std::set<long long>{second} ||
        database.toggle_favorite(second)) {
        return 22;
    }

    const auto root_collection = database.create_collection("Examples");
    const auto same_root = database.create_collection("examples");
    const auto child = database.create_collection("Animated", root_collection);
    const auto grandchild = database.create_collection("More", child);
    if (root_collection != same_root || database.collection_depth(grandchild) != 2) {
        return 7;
    }
    const auto wechat_source = database.get_or_create_source_collection(
        "微信收藏 - wxid_test", "wechat_source", "wechat:wxid_test");
    if (database.collection(wechat_source).value("kind", "") !=
            "wechat_source" ||
        database.get_or_create_source_collection(
            "微信收藏 - wxid_test", "wechat_source", "wechat:wxid_test") !=
            wechat_source) {
        return 23;
    }
    database.add_to_collection(first, root_collection);
    database.add_to_collection(second, child);
    database.add_to_collection(third, grandchild);
    if (database.count_collection_tree(root_collection) != 3 ||
        ids(database.search("", {}, child)) != std::vector<long long>{second}) {
        return 8;
    }
    database.reorder_collections({child, root_collection});
    if (database.collections().at(0).at("id") != child) {
        return 9;
    }

    const auto batch =
        database.create_collection_with_memes("Batch", {first, second});
    if (ids(database.search("", {}, batch)) !=
            std::vector<long long>{first, second} ||
        ids(database.meme_collections(first)) !=
            std::vector<long long>{root_collection, batch}) {
        return 10;
    }
    bool duplicate_rejected = false;
    try {
        database.create_collection_with_memes("batch", {third});
    } catch (const std::invalid_argument&) {
        duplicate_rejected = true;
    }
    if (!duplicate_rejected) {
        return 11;
    }
    const auto other = database.create_collection("Other");
    database.add_to_collection(first, other);
    database.move_meme_to_collection(first, batch, child);
    if (ids(database.search("", {}, batch)) != std::vector<long long>{second} ||
        ids(database.search("", {}, child)) !=
            std::vector<long long>{first, second} ||
        ids(database.meme_collections(first)) !=
            std::vector<long long>{root_collection, child, other}) {
        return 12;
    }

    database.record_use(first);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    database.record_use(second);
    if (ids(database.recent()) != std::vector<long long>{second, first}) {
        return 13;
    }
    database.remove_from_recent(second);
    if (ids(database.recent()) != std::vector<long long>{first}) {
        return 14;
    }

    database.set_meme_tags(first, {"updated"});
    if (database.meme_tags(first) != std::vector<std::string>{"updated"}) {
        return 15;
    }
    database.update_meme(first, {{"original_name", "Alpha 2"},
                                 {"is_animated", true}});
    if (database.get_by_id(first).at("original_name") != "Alpha 2") {
        return 16;
    }

    database.delete_meme(first);
    if (!database.get_by_id(first).is_null() || database.is_favorite(first) ||
        !database.recent().empty()) {
        return 17;
    }
    database.delete_collection(root_collection);
    database.delete_collection(batch);
    database.delete_collection(other);
    database.delete_collection(wechat_source);
    if (!database.collections().empty()) {
        return 18;
    }

    {
        ohmymeme::Database system_database(root / "system-orders.db");
        const auto static_first = system_database.add_meme(
            "static-a.png", "system-a", 2, 2, 20, "image/png", "Static A",
            {}, std::nullopt, 0, false);
        const auto static_second = system_database.add_meme(
            "static-b.png", "system-b", 2, 2, 20, "image/png", "Static B",
            {}, std::nullopt, 0, false);
        const auto animated_first = system_database.add_meme(
            "animated-a.gif", "system-c", 2, 2, 21, "image/gif",
            "Animated A", {}, std::nullopt, 0, true);
        const auto animated_second = system_database.add_meme(
            "animated-b.gif", "system-d", 2, 2, 21, "image/gif",
            "Animated B", {}, std::nullopt, 0, true);

        system_database.reorder_system_memes(
            false, {static_second, static_first});
        system_database.reorder_system_memes(
            true, {animated_second, animated_first});
        if (ids(system_database.system_memes(false)) !=
                std::vector<long long>{static_second, static_first} ||
            ids(system_database.system_memes(true)) !=
                std::vector<long long>{animated_second, animated_first}) {
            return 19;
        }
        if (ids(system_database.search("", {}, std::nullopt, false, false,
                                       0, -1)) !=
                std::vector<long long>{static_second, static_first} ||
            ids(system_database.search("", {}, std::nullopt, false, true,
                                       0, -1)) !=
                std::vector<long long>{animated_second, animated_first}) {
            return 22;
        }

        const auto appended_static = system_database.add_meme(
            "static-c.png", "system-e", 2, 2, 20, "image/png", "Static C",
            {}, std::nullopt, 0, false);
        const auto appended_animated = system_database.add_meme(
            "animated-c.gif", "system-f", 2, 2, 21, "image/gif",
            "Animated C", {}, std::nullopt, 0, true);
        if (ids(system_database.system_memes(false)) !=
                std::vector<long long>{static_second, static_first,
                                       appended_static} ||
            ids(system_database.system_memes(true)) !=
                std::vector<long long>{animated_second, animated_first,
                                       appended_animated}) {
            return 20;
        }

        bool duplicate_reorder_rejected = false;
        try {
            system_database.reorder_system_memes(
                false, {appended_static, appended_static});
        } catch (const std::invalid_argument&) {
            duplicate_reorder_rejected = true;
        }
        bool mismatched_reorder_rejected = false;
        try {
            system_database.reorder_system_memes(
                false, {static_first, animated_first});
        } catch (const std::invalid_argument&) {
            mismatched_reorder_rejected = true;
        }
        if (!duplicate_reorder_rejected || !mismatched_reorder_rejected ||
            ids(system_database.system_memes(false)) !=
                std::vector<long long>{static_second, static_first,
                                       appended_static}) {
            return 21;
        }
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
