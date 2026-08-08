#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace ohmymeme {

class BridgeDispatcher;

// Detects QQ-compatible image bytes by magic number.
std::string detect_adb_image_extension(const std::string& bytes);

// Returns the default Native ADB directory under LOCALAPPDATA.
std::filesystem::path default_adb_directory();

struct AdbImportCallbacks {
    std::function<std::filesystem::path(const std::filesystem::path&)>
        choose_output;
    std::function<bool()> open_folder;
    std::function<bool()> open_help;
};

class AdbImportService {
public:
    explicit AdbImportService(std::filesystem::path data_directory);
    ~AdbImportService();

    AdbImportService(const AdbImportService&) = delete;
    AdbImportService& operator=(const AdbImportService&) = delete;

    // Starts the background phone-cache export if no task is running.
    bool start();

    // Returns a polling-compatible snapshot for the settings UI.
    nlohmann::json progress() const;

    // Requests cooperative cancellation and cleans temporary state at exit.
    void cancel();

    // Saves the completed temporary ZIP using the injected file-dialog hook.
    nlohmann::json save_zip(const AdbImportCallbacks& callbacks);

    // Extracts a platform-tools ZIP with traversal protection.
    bool extract_zip(const std::filesystem::path& archive,
                     const std::filesystem::path& destination);

    // Packages the top-level QQ_Favorite files into a ZIP.
    bool package_zip(const std::filesystem::path& source,
                     const std::filesystem::path& destination);

private:
    void worker();
    void set_state(const nlohmann::json& values);
    bool run_adb(const std::vector<std::wstring>& arguments,
                 std::string& output, std::string& error, int timeout_seconds);
    bool find_or_download_adb(std::filesystem::path& executable);
    bool download_adb(const std::filesystem::path& destination);

    std::filesystem::path data_directory_;
    std::filesystem::path adb_executable_;
    mutable std::mutex mutex_;
    nlohmann::json state_;
    std::filesystem::path pending_zip_;
    std::atomic<bool> cancel_requested_ = false;
    std::jthread worker_;
};

// Binds the Python-compatible ADB settings-page methods.
void bind_adb_import_api(BridgeDispatcher& bridge, AdbImportService& service,
                         const AdbImportCallbacks& callbacks = {});

}  // namespace ohmymeme
