#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

namespace ohmymeme {

class SettingsStore {
public:
    explicit SettingsStore(std::filesystem::path path,
                           std::string legacy_machine_id = {});

    // Returns the current merged settings.
    [[nodiscard]] BridgeDispatcher::Json get() const;

    // Merges and persists a partial settings object.
    void update(const BridgeDispatcher::Json& values);

    // Restores defaults and persists them.
    [[nodiscard]] BridgeDispatcher::Json reset();

private:
    void load();
    void save_locked();

    std::filesystem::path path_;
    std::string legacy_machine_id_;
    BridgeDispatcher::Json values_;
    bool backup_required_ = false;
    mutable std::mutex mutex_;
};

struct SettingsApiCallbacks {
    std::function<bool()> get_auto_start;
    std::function<void(bool, bool)> set_auto_start;
    std::function<void(const std::string&)> hotkey_changed;
    std::function<void(const std::string&)> quick_collect_hotkey_changed;
    std::function<void()> refresh_main;
    std::function<BridgeDispatcher::Json()> get_hidden_collections;
    std::function<BridgeDispatcher::Json(long long, bool)> set_collection_hidden;
    std::function<void()> reset_collection_visibility;
    std::function<BridgeDispatcher::Json()> delete_suggestion_model;
    std::function<BridgeDispatcher::Json()> rebuild_suggestion_index;
    std::function<BridgeDispatcher::Json()> get_suggestion_model_progress;
    std::function<BridgeDispatcher::Json()> cancel_suggestion_model_download;
    std::function<BridgeDispatcher::Json()> stop_suggestion_index_build;
    std::function<BridgeDispatcher::Json()> recheck_suggestion_build_resources;
    std::function<BridgeDispatcher::Json()> release_suggestion_model_memory;
    std::function<void(bool enabled, bool newly_enabled)> suggestion_settings_changed;
};

enum class SettingsApiSurface { Main, Settings };

// Returns the Python-compatible configuration defaults.
[[nodiscard]] BridgeDispatcher::Json default_settings();

// Binds the minimum settings-window API surface.
void bind_settings_api(BridgeDispatcher& bridge, SettingsStore& store);
void bind_settings_api(BridgeDispatcher& bridge, SettingsStore& store,
                       const SettingsApiCallbacks& callbacks,
                       SettingsApiSurface surface = SettingsApiSurface::Settings);

}  // namespace ohmymeme
