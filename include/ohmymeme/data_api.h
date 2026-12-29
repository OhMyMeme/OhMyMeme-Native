#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>

namespace ohmymeme {

class Database;
class SettingsStore;

struct DataApiPaths {
    std::filesystem::path cache;
    std::filesystem::path thumbnails;
    std::filesystem::path manifest;
};

struct DataApiCallbacks {
    std::function<void(long long)> meme_deleted;
    std::function<void()> suggestion_metadata_changed;
};

// Returns hidden virtual and real collections for settings restoration.
[[nodiscard]] BridgeDispatcher::Json hidden_collections(
    Database& database, SettingsStore& settings);

// Updates one virtual or real collection visibility state.
[[nodiscard]] BridgeDispatcher::Json set_collection_hidden(
    Database& database, SettingsStore& settings, long long collection_id,
    bool hidden);

// Binds database-backed main-window methods with Python-compatible JSON shapes.
void bind_data_api(BridgeDispatcher& bridge, Database& database,
                   SettingsStore& settings, const DataApiPaths& paths,
                   const DataApiCallbacks& callbacks = {});

}  // namespace ohmymeme
