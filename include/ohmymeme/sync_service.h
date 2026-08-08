#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace ohmymeme {

class Database;
class SettingsStore;

using SyncCancelCallback = std::function<bool()>;

class SyncCancelledError : public std::runtime_error {
public:
    SyncCancelledError();
};

class SyncBackend {
public:
    virtual ~SyncBackend() = default;

    virtual void connect() = 0;
    virtual void ensure_directory(const std::string& path) = 0;
    virtual void write(const std::string& path,
                       const std::vector<unsigned char>& bytes) = 0;
    virtual void write_cancellable(const std::string& path,
                                   const std::vector<unsigned char>& bytes,
                                   const SyncCancelCallback& cancelled);
    virtual void write_atomic(const std::string& path,
                              const std::vector<unsigned char>& bytes,
                              const SyncCancelCallback& cancelled);
    virtual std::vector<unsigned char> read(const std::string& path) = 0;
    virtual std::vector<unsigned char> read_cancellable(
        const std::string& path, const SyncCancelCallback& cancelled);
    virtual bool exists(const std::string& path) = 0;
    virtual bool remove(const std::string& path) = 0;
    virtual std::vector<std::string> list(const std::string& path) = 0;
    virtual void test_connection();
    virtual void close() = 0;
};

class MemorySyncBackend final : public SyncBackend {
public:
    void connect() override;
    void ensure_directory(const std::string& path) override;
    void write(const std::string& path,
               const std::vector<unsigned char>& bytes) override;
    std::vector<unsigned char> read(const std::string& path) override;
    bool exists(const std::string& path) override;
    bool remove(const std::string& path) override;
    std::vector<std::string> list(const std::string& path) override;
    void close() override;

private:
    std::mutex mutex_;
    std::map<std::string, std::vector<unsigned char>> files_;
};

using SyncBackendFactory =
    std::function<std::shared_ptr<SyncBackend>(const nlohmann::json&)>;

class SyncService {
public:
    SyncService(Database& database, SettingsStore& settings,
                std::filesystem::path cache_directory,
                std::filesystem::path thumbnail_directory,
                std::filesystem::path manifest_path,
                SyncBackendFactory backend_factory);

    nlohmann::json push(std::optional<bool> delete_remote = std::nullopt);
    nlohmann::json pull(std::optional<bool> remove_local = std::nullopt);
    nlohmann::json cancel();
    nlohmann::json progress() const;
    std::string test();
    nlohmann::json delete_all_local();
    nlohmann::json delete_all_remote();
    nlohmann::json remote_orphans(bool remove);
    nlohmann::json check_status();
    nlohmann::json run_auto_sync();

private:
    std::shared_ptr<SyncBackend> make_backend() const;
    std::string remote_root() const;
    void set_state(const nlohmann::json& values);
    void apply_collections(const nlohmann::json& collections,
                           const std::optional<long long>& parent_id);

    Database& database_;
    SettingsStore& settings_;
    std::filesystem::path cache_directory_;
    std::filesystem::path thumbnail_directory_;
    std::filesystem::path manifest_path_;
    SyncBackendFactory backend_factory_;
    mutable std::mutex state_mutex_;
    std::mutex run_mutex_;
    std::mutex active_backend_mutex_;
    std::weak_ptr<SyncBackend> active_backend_;
    std::atomic_bool sync_active_ = false;
    std::atomic_bool cancel_requested_ = false;
    nlohmann::json state_;
};

// Creates the transport selected by sync_type.
std::shared_ptr<SyncBackend> create_configured_sync_backend(
    const nlohmann::json& settings);

struct SyncApiCallbacks {
    std::function<void()> refresh_main;
};

// Binds main/settings synchronization methods with their original names.
void bind_sync_api(BridgeDispatcher& bridge, SyncService& service,
                   bool include_main_methods, bool include_settings_methods,
                   const SyncApiCallbacks& callbacks = {});

}  // namespace ohmymeme
