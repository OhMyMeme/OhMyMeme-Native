#include "ohmymeme/database.h"
#include "ohmymeme/manifest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

namespace {

nlohmann::json read_json(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return nlohmann::json::parse(input);
}

}  // namespace

int main() {
    const std::filesystem::path fixture_root = TEST_FIXTURE_ROOT;
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-manifest-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / "cache");
    std::filesystem::copy_file(fixture_root / "memes.db", root / "memes.db");
    std::filesystem::copy(fixture_root / "cache", root / "cache",
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::overwrite_existing);

    ohmymeme::Database database(root / "memes.db");
    const auto path = root / "meme-index.json";
    const auto built = ohmymeme::build_manifest(database, root / "cache", path);
    const auto expected = read_json(fixture_root / "meme-index.json");
    if (built != expected || read_json(path) != expected ||
        std::filesystem::exists(path.string() + ".tmp")) {
        return 1;
    }

    if (ohmymeme::load_manifest(root / "missing.json") !=
        nlohmann::json{{"version", 3},
                       {"memes", nlohmann::json::array()},
                       {"collections", nlohmann::json::array()}}) {
        return 2;
    }

    const auto v2_path = root / "v2.json";
    {
        std::ofstream output(v2_path, std::ios::binary);
        output << R"({"version":2,"memes":[],"collections":[{"name":"A","filenames":["a.png"],"ignored":true},7]})";
    }
    const auto v2 = ohmymeme::load_manifest(v2_path);
    if (v2.at("version") != 3 ||
        v2.at("collections") !=
            nlohmann::json::array({{{"name", "A"},
                                    {"filenames", {"a.png"}}}})) {
        return 3;
    }

    const auto damaged_path = root / "damaged.json";
    {
        std::ofstream output(damaged_path, std::ios::binary);
        output << "{";
    }
    if (!ohmymeme::load_manifest(damaged_path).at("memes").empty()) {
        return 4;
    }

    const auto empty_id = database.create_collection("Empty Group");
    const auto with_empty =
        ohmymeme::build_manifest(database, root / "cache", path);
    bool found_empty = false;
    for (const auto& collection : with_empty.at("collections")) {
        if (collection.at("name") == "Empty Group" &&
            collection.at("filenames").empty()) {
            found_empty = true;
        }
    }
    const auto collection_rows = database.collections();
    if (!found_empty || collection_rows.empty() ||
        std::none_of(collection_rows.begin(), collection_rows.end(),
                     [empty_id](const auto& row) {
                         return row.at("id") == empty_id;
                     })) {
        return 5;
    }

    const auto first_meme = database.search("", {}, std::nullopt, false,
                                            std::nullopt, 0, 1)
                                .at(0);
    database.set_suggestion_override(
        first_meme.at("id"), true, {"manual-trigger"}, {"manual-exclude"},
        {"manual-context"});
    const auto with_override =
        ohmymeme::build_manifest(database, root / "cache", path);
    const auto filename = first_meme.at("filename").get<std::string>();
    const auto found_meme = std::find_if(
        with_override.at("memes").begin(), with_override.at("memes").end(),
        [&filename](const auto& meme) {
            return meme.at("filename").get<std::string>() == filename;
        });
    if (found_meme == with_override.at("memes").end() ||
        !found_meme->contains("suggestion_override") ||
        found_meme->at("suggestion_override") !=
            nlohmann::json{{"disabled", true},
                           {"trigger_phrases", {"manual-trigger"}},
                           {"excluded_phrases", {"manual-exclude"}},
                           {"contexts", {"manual-context"}}}) {
        return 6;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
