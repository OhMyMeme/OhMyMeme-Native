#include "ohmymeme/input_api.h"

#include "ohmymeme/bridge_dispatcher.h"
#include "ohmymeme/database.h"

#include <filesystem>
#include <fstream>

int main() {
    const std::filesystem::path fixture_root = TEST_FIXTURE_ROOT;
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-input-api-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / "cache");
    ohmymeme::Database database(root / "memes.db");
    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::InputApiCallbacks callbacks;
    int meme_changes = 0;
    callbacks.memes_changed = [&] { ++meme_changes; };
    callbacks.select_files = [fixture_root] {
        return std::vector<std::filesystem::path>{fixture_root / "cache" /
                                                  "a.png"};
    };
    callbacks.select_directory = [root] {
        return root / "folder";
    };
    callbacks.clipboard_files = [fixture_root] {
        return std::vector<std::filesystem::path>{fixture_root / "cache" /
                                                  "b.gif"};
    };
    ohmymeme::bind_input_api(bridge, database, root / "cache",
                             root / "meme-index.json", callbacks);
    const auto invoke = [&bridge](std::string method) {
        return nlohmann::json::parse(bridge.dispatch(
            nlohmann::json{{"id", 1},
                           {"method", method},
                           {"args", nlohmann::json::array()}}
                .dump()));
    };
    const auto imported = invoke("import_memes");
    const auto count_after_import = database.count();
    if (imported.at("result") != true || count_after_import != 1 ||
        meme_changes != 1) {
        return 1;
    }
    const auto clipboard = invoke("import_from_clipboard").at("result");
    if (!clipboard.at("ok") || clipboard.at("id") <= 0 ||
        clipboard.at("name") != "b" || database.count() != 2) {
        return 2;
    }
    const auto duplicate = invoke("import_from_clipboard").at("result");
    if (!duplicate.at("ok") || duplicate.at("id") != clipboard.at("id") ||
        duplicate.at("name") != "b" || database.count() != 2) {
        return 5;
    }
    std::filesystem::create_directories(root / "folder" / "nested");
    std::filesystem::copy_file(fixture_root / "cache" / "a.png",
                               root / "folder" / "top.png");
    std::filesystem::copy_file(fixture_root / "cache" / "b.gif",
                               root / "folder" / "nested" / "anim.gif");
    std::filesystem::copy_file(fixture_root / "cache" / "c.webp",
                               root / "folder" / "nested" / "wrong.bin");
    std::ofstream(root / "folder" / "nested" / "ignored.txt")
        << "not an image";
    std::ofstream(root / "folder" / "nested" / "broken.png")
        << "not an image";
    const auto folder = invoke("import_folder").at("result");
    if (!folder.at("ok") || folder.at("scanned") != 5 ||
        folder.at("imported") != 1 || folder.at("duplicates") != 2 ||
        folder.at("skipped") != 1 || folder.at("failed") != 1 ||
        database.count() != 3) {
        return 13;
    }
    callbacks.select_files = [] { return std::vector<std::filesystem::path>{}; };
    callbacks.select_directory = [] { return std::filesystem::path{}; };
    ohmymeme::BridgeDispatcher cancelled_bridge;
    ohmymeme::bind_input_api(cancelled_bridge, database, root / "cache",
                             root / "meme-index.json", callbacks);
    const auto cancelled = nlohmann::json::parse(cancelled_bridge.dispatch(
        nlohmann::json{{"id", 2},
                       {"method", "import_memes"},
                       {"args", nlohmann::json::array()}}
            .dump()));
    if (cancelled.at("result") != false) {
        return 3;
    }
    const auto folder_cancelled = nlohmann::json::parse(
        cancelled_bridge.dispatch(nlohmann::json{
            {"id", 4},
            {"method", "import_folder"},
            {"args", nlohmann::json::array()}}
                                      .dump()))
                                      .at("result");
    if (folder_cancelled.at("ok") || !folder_cancelled.at("cancelled")) {
        return 14;
    }
    ohmymeme::BridgeDispatcher settings_bridge;
    ohmymeme::bind_input_api(settings_bridge, database, root / "cache",
                             root / "meme-index.json", callbacks, false);
    const auto clipboard_missing = nlohmann::json::parse(
        settings_bridge.dispatch(nlohmann::json{
            {"id", 3},
            {"method", "import_from_clipboard"},
            {"args", nlohmann::json::array()}}
                                     .dump()));
    if (clipboard_missing.at("ok") ||
        clipboard_missing.at("error").at("code") != "method_not_found") {
        return 4;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
