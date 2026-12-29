#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

class Database;
class SettingsStore;

struct DownloadResponse {
    std::vector<unsigned char> bytes;
    std::string content_type;
};

struct NetworkApiCallbacks {
    std::function<nlohmann::json()> check_connectivity;
    std::function<DownloadResponse(const std::string&)> download;
    std::function<void(const std::string&, const std::string&)> log;
    std::function<std::filesystem::path()> choose_log_output;
    std::function<nlohmann::json()> diagnostic_state;
    std::function<void()> memes_changed;
};

// Binds connectivity to both windows and browser-image helpers to the main UI.
void bind_network_api(BridgeDispatcher& bridge, Database& database,
                      SettingsStore& settings,
                      const std::filesystem::path& cache_directory,
                      const std::filesystem::path& manifest_path,
                      const NetworkApiCallbacks& callbacks,
                      bool include_main_methods);

}  // namespace ohmymeme
