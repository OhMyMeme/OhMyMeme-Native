#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace ohmymeme {

class Database;
class BridgeDispatcher;
class SettingsStore;

using QqntStopCallback = std::function<bool()>;
using QqntProgressCallback =
    std::function<void(const nlohmann::json&, const nlohmann::json&)>;
using QqntRefreshCallback = std::function<nlohmann::json()>;

struct QqntLocalTime {
    std::string date;
    int hour = 0;
    int minute = 0;
};

// Returns the standard QQNT UserDataInfo.ini path.
std::filesystem::path default_qqnt_ini_path();

// Detects local QQNT accounts without modifying QQ source data.
nlohmann::json inspect_qqnt_environment(
    const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path = {});

// Lists recognized and unsupported files for one QQNT account.
nlohmann::json list_qqnt_emoji_files(
    const std::string& qq_number, const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path = {});

nlohmann::json refresh_qqnt_favorites();

bool qqnt_refresh_allows_sync(const nlohmann::json& refresh_result);

// Imports one QQNT account through the shared atomic import service.
nlohmann::json import_qqnt_account(
    const std::string& qq_number, Database& database,
    const std::filesystem::path& data_directory,
    const std::filesystem::path& cache_directory,
    const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path = {},
    QqntStopCallback should_stop = {},
    QqntProgressCallback on_progress = {});

// Returns whether configured daily QQNT sync is due at the supplied time.
bool should_run_qqnt_daily_sync(const nlohmann::json& settings,
                                const QqntLocalTime& now);

// Returns whether configured daily WeChat sync is due at the supplied time.
bool should_run_wechat_daily_sync(const nlohmann::json& settings,
                                  const QqntLocalTime& now);

// Returns the current local date and minute for production scheduling.
QqntLocalTime current_qqnt_local_time();

class QqntService {
public:
    QqntService(Database& database, SettingsStore& settings,
                std::filesystem::path data_directory,
                std::filesystem::path cache_directory,
                std::filesystem::path manifest_path);
    QqntService(Database& database, SettingsStore& settings,
                std::filesystem::path data_directory,
                std::filesystem::path cache_directory,
                std::filesystem::path manifest_path,
                QqntRefreshCallback refresh_favorites);
    ~QqntService();

    QqntService(const QqntService&) = delete;
    QqntService& operator=(const QqntService&) = delete;

    // Returns local QQNT environment and account counts.
    nlohmann::json inspect_environment() const;

    // Starts one account import unless another QQNT task is running.
    bool start_import(const std::string& qq_number);

    // Starts an isolated multi-account manual or daily synchronization.
    bool start_sync(const std::vector<std::string>& accounts,
                    const std::string& task_type);

    // Returns the current polling state.
    nlohmann::json progress() const;

    // Requests cooperative cancellation of the active task.
    void cancel();

    // Sets the UI refresh callback used after successful imports.
    void set_refresh_callback(std::function<void()> callback);

private:
    std::pair<std::filesystem::path, std::filesystem::path>
    configured_paths() const;
    bool begin_task(const std::string& task_type,
                    const std::function<void()>& worker);
    void update_state(const nlohmann::json& values);
    void append_log(const std::string& message);
    void finish_error(const std::string& error);

    Database& database_;
    SettingsStore& settings_;
    std::filesystem::path data_directory_;
    std::filesystem::path cache_directory_;
    std::filesystem::path manifest_path_;
    mutable std::mutex state_mutex_;
    nlohmann::json state_;
    std::atomic<bool> cancel_requested_ = false;
    std::jthread worker_;
    QqntRefreshCallback refresh_favorites_;
    std::function<void()> refresh_callback_;
};

struct QqntApiCallbacks {
    std::function<std::optional<std::filesystem::path>()> pick_ini;
    std::function<std::optional<std::filesystem::path>()> pick_userdata;
};

// Binds the Python-compatible QQNT settings-window API.
void bind_qqnt_api(BridgeDispatcher& bridge, QqntService& service,
                   SettingsStore& settings,
                   const QqntApiCallbacks& callbacks = {});

}  // namespace ohmymeme
