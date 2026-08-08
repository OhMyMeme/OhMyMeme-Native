#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace ohmymeme {

// Compares two semantic versions and returns -1, 0, or 1.
int compare_versions(const std::string& left, const std::string& right);

// Selects the newest Windows installer asset from GitHub release JSON.
nlohmann::json select_release(const nlohmann::json& releases,
                              const std::string& current_version);

using InstallerSignatureVerifier = std::function<bool(
    const std::filesystem::path&, const std::string&)>;

// Validates the release hash and exact Authenticode publisher before launch.
bool validate_update_installer(
    const std::filesystem::path& path, const std::string& expected_sha256,
    const std::string& expected_publisher,
    const InstallerSignatureVerifier& signature_verifier = {});

struct UpdateSecurityPolicy {
    std::string publisher;
    std::function<bool(const std::filesystem::path&, const std::string&,
                       const std::string&)>
        validate_installer;
};

class UpdateService {
public:
    explicit UpdateService(UpdateSecurityPolicy policy = {});
    ~UpdateService();

    UpdateService(const UpdateService&) = delete;
    UpdateService& operator=(const UpdateService&) = delete;

    // Queries the release API with mirror fallback.
    nlohmann::json check_latest(bool debug = false);

    // Starts one background installer download.
    bool start_download(const std::string& url);

    // Returns a snapshot of download state.
    nlohmann::json progress() const;

    // Launches the completed installer with the Windows shell.
    bool run_downloaded_installer();

    // Downloads an installer synchronously for legacy bridge compatibility.
    std::filesystem::path download_release(const std::string& url);

    // Revalidates and launches a synchronously downloaded installer.
    bool run_downloaded_installer(const std::filesystem::path& path,
                                  const std::string& url);

private:
    struct ApprovedDownload {
        std::string url;
        std::string sha256;
    };

    std::optional<ApprovedDownload> approved_download(
        const std::string& url) const;
    void download_worker(std::string url);

    mutable std::mutex mutex_;
    nlohmann::json state_;
    UpdateSecurityPolicy policy_;
    std::optional<ApprovedDownload> approved_download_;
    std::thread worker_;
};

// Binds the updater methods shared by the main and settings windows.
void bind_update_api(BridgeDispatcher& bridge, UpdateService& updater,
                     const std::function<void()>& request_quit = {});

}  // namespace ohmymeme
