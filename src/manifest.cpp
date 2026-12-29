#include "ohmymeme/manifest.h"

#include "ohmymeme/database.h"

#include <windows.h>

#include <fstream>
#include <map>
#include <string>

namespace ohmymeme {
namespace {

nlohmann::json empty_manifest() {
    return {{"version", 3},
            {"memes", nlohmann::json::array()},
            {"collections", nlohmann::json::array()}};
}

std::string unix_mtime(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard,
                              &attributes)) {
        return {};
    }
    ULARGE_INTEGER ticks{};
    ticks.LowPart = attributes.ftLastWriteTime.dwLowDateTime;
    ticks.HighPart = attributes.ftLastWriteTime.dwHighDateTime;
    constexpr unsigned long long kEpochDifference = 11644473600ULL;
    const auto seconds = ticks.QuadPart / 10000000ULL;
    if (seconds < kEpochDifference) {
        return {};
    }
    return std::to_string(seconds - kEpochDifference);
}

nlohmann::json build_collection_tree(Database& database,
                                     const nlohmann::json& collections,
                                     const nlohmann::json& parent_id) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& collection : collections) {
        if (collection.at("parent_id") != parent_id) {
            continue;
        }
        const auto id = collection.at("id").get<long long>();
        const auto rows = database.search("", {}, id, false, std::nullopt, 0,
                                          999999);
        nlohmann::json filenames = nlohmann::json::array();
        for (const auto& row : rows) {
            filenames.push_back(row.at("filename"));
        }
        auto children = build_collection_tree(database, collections, id);
        nlohmann::json item = {{"name", collection.at("name")},
                               {"filenames", std::move(filenames)}};
        if (!children.empty()) {
            item["children"] = std::move(children);
        }
        items.push_back(std::move(item));
    }
    return items;
}

void write_atomic(const std::filesystem::path& path,
                  const nlohmann::json& data) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        return;
    }
    auto temporary = path;
    temporary += L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            return;
        }
        output << data.dump(2);
        if (!output) {
            output.close();
            std::filesystem::remove(temporary, error);
            return;
        }
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
    }
}

}  // namespace

nlohmann::json build_manifest(Database& database,
                              const std::filesystem::path& cache_directory,
                              const std::filesystem::path& output_path) {
    const auto rows = database.search("", {}, std::nullopt, false, std::nullopt,
                                      0, 999999);
    std::map<long long, SuggestionOverride> suggestion_overrides;
    for (auto override : database.suggestion_overrides()) {
        suggestion_overrides.emplace(override.meme_id, std::move(override));
    }
    nlohmann::json memes = nlohmann::json::array();
    for (const auto& row : rows) {
        const auto filename = row.at("filename").get<std::string>();
        const auto file_path = cache_directory / filename;
        auto meme = nlohmann::json{
            {"filename", filename},
            {"name", row.value("original_name", file_path.stem().string())},
            {"sha256", row.value("file_hash", std::string())},
            {"file_size", row.value("file_size", 0LL)},
            {"mtime", std::filesystem::exists(file_path) ? unix_mtime(file_path)
                                                          : std::string()},
        };
        if (const auto found = suggestion_overrides.find(
                row.at("id").get<long long>());
            found != suggestion_overrides.end()) {
            const auto& override = found->second;
            meme["suggestion_override"] = {
                {"disabled", override.disabled},
                {"trigger_phrases", override.trigger_phrases},
                {"excluded_phrases", override.excluded_phrases},
                {"contexts", override.contexts}};
        }
        memes.push_back(std::move(meme));
    }
    const auto raw_collections = database.collections();
    auto data = nlohmann::json{
        {"version", 3},
        {"memes", std::move(memes)},
        {"collections",
         build_collection_tree(database, raw_collections, nullptr)},
    };
    write_atomic(output_path, data);
    return data;
}

nlohmann::json load_manifest(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) {
        return empty_manifest();
    }
    try {
        std::ifstream input(path, std::ios::binary);
        auto data = nlohmann::json::parse(input);
        if (data.value("version", 2) < 3) {
            if (data.contains("collections") &&
                data.at("collections").is_array()) {
                nlohmann::json converted = nlohmann::json::array();
                for (const auto& collection : data.at("collections")) {
                    if (!collection.is_object() ||
                        !collection.contains("name")) {
                        continue;
                    }
                    converted.push_back({
                        {"name", collection.at("name")},
                        {"filenames",
                         collection.value("filenames", nlohmann::json::array())},
                    });
                }
                data["collections"] = std::move(converted);
            }
            data["version"] = 3;
        }
        return data;
    } catch (...) {
        return empty_manifest();
    }
}

}  // namespace ohmymeme
