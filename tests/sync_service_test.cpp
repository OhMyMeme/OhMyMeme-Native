#include "ohmymeme/sync_service.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/settings_api.h"

#include <filesystem>
#include <fstream>
#include <atomic>
#include <map>
#include <mutex>

namespace {

nlohmann::json call(ohmymeme::BridgeDispatcher& bridge,
                    const std::string& method,
                    nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(
        nlohmann::json{{"id", 1}, {"method", method}, {"args", args}}.dump()));
}

std::vector<unsigned char> read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>()};
}

class ControlledSyncBackend final : public ohmymeme::SyncBackend {
public:
    void connect() override {}
    void ensure_directory(const std::string&) override {}
    void write(const std::string& path,
               const std::vector<unsigned char>& bytes) override {
        std::lock_guard lock(mutex_);
        files_[path] = bytes;
    }
    void write_cancellable(
        const std::string& path, const std::vector<unsigned char>& bytes,
        const ohmymeme::SyncCancelCallback& cancelled) override {
        if (path.find("/memes/") != std::string::npos) {
            const auto write_number = ++meme_writes;
            if (cancel_on_write > 0 && write_number == cancel_on_write && hook) {
                hook();
            }
        }
        if (cancelled && cancelled()) {
            throw ohmymeme::SyncCancelledError();
        }
        write(path, bytes);
    }
    void write_atomic(
        const std::string& path, const std::vector<unsigned char>& bytes,
        const ohmymeme::SyncCancelCallback&) override {
        ++atomic_writes;
        write(path, bytes);
    }
    std::vector<unsigned char> read(const std::string& path) override {
        std::lock_guard lock(mutex_);
        return files_.at(path);
    }
    std::vector<unsigned char> read_cancellable(
        const std::string& path,
        const ohmymeme::SyncCancelCallback& cancelled) override {
        if (path.find("/memes/") != std::string::npos) {
            const auto read_number = ++meme_reads;
            if (cancel_on_read > 0 && read_number == cancel_on_read && hook) {
                hook();
            }
        }
        if (cancelled && cancelled()) {
            throw ohmymeme::SyncCancelledError();
        }
        return read(path);
    }
    bool exists(const std::string& path) override {
        std::lock_guard lock(mutex_);
        return files_.contains(path);
    }
    bool remove(const std::string& path) override {
        std::lock_guard lock(mutex_);
        return files_.erase(path) > 0;
    }
    std::vector<std::string> list(const std::string& path) override {
        std::lock_guard lock(mutex_);
        const auto prefix = path + "/";
        std::vector<std::string> result;
        for (const auto& [name, bytes] : files_) {
            static_cast<void>(bytes);
            if (name.starts_with(prefix)) {
                result.push_back(name.substr(prefix.size()));
            }
        }
        return result;
    }
    void close() override {}

    std::function<void()> hook;
    std::atomic_int cancel_on_write = 0;
    std::atomic_int cancel_on_read = 0;
    std::atomic_int meme_writes = 0;
    std::atomic_int meme_reads = 0;
    std::atomic_int atomic_writes = 0;

private:
    std::mutex mutex_;
    std::map<std::string, std::vector<unsigned char>> files_;
};

}  // namespace

int main() {
    ohmymeme::clear_diagnostic_log();
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeSyncServiceTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto cache = root / L"cache";
    const auto thumbnails = root / L"thumbnails";
    const auto manifest = root / L"meme-index.json";

    ohmymeme::Database database(root / L"memes.db");
    ohmymeme::SettingsStore settings(root / L"config.json");
    settings.update({{"sync_type", "memory"}, {"sync_threads", 3}});
    const auto fixture = std::filesystem::path(TEST_FIXTURE_ROOT) /
                         L"cache" / L"a.png";
    const auto imported = ohmymeme::import_meme_files(
        database, cache, {{fixture, "Alpha"}});
    if (imported.at("imported") != 1) {
        return 1;
    }
    const auto collection = database.create_collection("Shared");
    database.add_to_collection(imported.at("ids").at(0), collection);
    database.set_suggestion_override(
        imported.at("ids").at(0), true, {"manual-trigger"},
        {"manual-exclude"}, {"manual-context"});

    auto backend = std::make_shared<ohmymeme::MemorySyncBackend>();
    ohmymeme::SyncService service(
        database, settings, cache, thumbnails, manifest,
        [backend](const nlohmann::json&) { return backend; });

    const auto first = service.push(false);
    if (first.at("uploaded") != 1 || first.at("skipped") != 0 ||
        !backend->exists("/meme-index.json") ||
        backend->list("/memes").size() != 1) {
        return 2;
    }
    const auto log_lines = ohmymeme::diagnostic_log_lines();
    const auto joined_logs = nlohmann::json(log_lines).dump();
    if (joined_logs.find("sync push started") == std::string::npos ||
        joined_logs.find("sync push completed") == std::string::npos) {
        return 12;
    }
    const auto second = service.push(false);
    if (second.at("uploaded") != 0 || second.at("skipped") != 1 ||
        service.progress().at("status") != "done") {
        return 3;
    }

    backend->write("/memes/orphan.bin", {'x'});
    const auto found = service.remote_orphans(false);
    if (!found.at("ok") || found.at("orphans").size() != 1 ||
        found.at("orphans").at(0) != "orphan.bin") {
        return 4;
    }
    const auto removed = service.remote_orphans(true);
    if (removed.at("removed") != 1 || backend->exists("/memes/orphan.bin")) {
        return 5;
    }

    const auto cleared = service.delete_all_local();
    if (!cleared.at("ok") || database.count() != 0) {
        return 6;
    }
    const auto pulled = service.pull(false);
    if (pulled.at("downloaded") != 1 || database.count() != 1 ||
        database.collections().empty() ||
        database.count("", database.collections().at(0).at("id")) != 1) {
        return 7;
    }
    const auto restored_overrides = database.suggestion_overrides();
    if (restored_overrides.size() != 1 ||
        !restored_overrides.front().disabled ||
        restored_overrides.front().trigger_phrases !=
            std::vector<std::string>{"manual-trigger"} ||
        restored_overrides.front().excluded_phrases !=
            std::vector<std::string>{"manual-exclude"} ||
        restored_overrides.front().contexts !=
            std::vector<std::string>{"manual-context"}) {
        return 38;
    }

    const auto status = service.check_status();
    if (!status.at("ok") || !status.at("synced") ||
        status.at("local_count") != 1 || status.at("remote_count") != 1) {
        return 8;
    }

    ohmymeme::BridgeDispatcher bridge;
    int refreshes = 0;
    ohmymeme::SyncApiCallbacks callbacks;
    callbacks.refresh_main = [&refreshes] { ++refreshes; };
    ohmymeme::bind_sync_api(bridge, service, true, true, callbacks);
    if (call(bridge, "sync_test").at("result") != "ok" ||
        !call(bridge, "get_sync_progress").at("ok") ||
        !call(bridge, "check_sync_status").at("result").at("ok")) {
        return 9;
    }
    if (!call(bridge, "delete_all_local").at("result").at("ok") ||
        !call(bridge, "sync_pull", {false}).at("result").at("ok") ||
        refreshes != 2 || database.count() != 1) {
        return 11;
    }

    const auto cloud = service.delete_all_remote();
    if (!cloud.at("ok") || cloud.at("deleted") != 1 ||
        backend->exists("/meme-index.json")) {
        return 10;
    }

    const auto cancel_root = root / L"cancel";
    const auto cancel_cache = cancel_root / L"cache";
    ohmymeme::Database cancel_database(cancel_root / L"memes.db");
    ohmymeme::SettingsStore cancel_settings(cancel_root / L"config.json");
    cancel_settings.update({{"sync_type", "memory"}});
    const auto fixture_root = std::filesystem::path(TEST_FIXTURE_ROOT) / L"cache";
    const auto cancel_imported = ohmymeme::import_meme_files(
        cancel_database, cancel_cache,
        {{fixture_root / L"a.png", "A"},
         {fixture_root / L"b.gif", "B"},
         {fixture_root / L"c.webp", "C"}});
    if (cancel_imported.at("imported") != 3) {
        return 13;
    }
    auto controlled = std::make_shared<ControlledSyncBackend>();
    ohmymeme::SyncService cancel_service(
        cancel_database, cancel_settings, cancel_cache,
        cancel_root / L"thumbnails", cancel_root / L"meme-index.json",
        [controlled](const nlohmann::json&) { return controlled; });
    nlohmann::json local_cleanup;
    nlohmann::json cloud_cleanup;
    nlohmann::json orphan_cleanup;
    controlled->cancel_on_write = 2;
    controlled->hook = [&] {
        local_cleanup = cancel_service.delete_all_local();
        cloud_cleanup = cancel_service.delete_all_remote();
        orphan_cleanup = cancel_service.remote_orphans(true);
        const auto requested = cancel_service.cancel();
        if (!requested.value("requested", false)) {
            throw std::runtime_error("cancel request was rejected");
        }
    };
    const auto cancelled = cancel_service.push(false);
    const auto checkpoint = nlohmann::json::parse(
        controlled->read("/meme-index.json"));
    if (!cancelled.value("cancelled", false) ||
        !cancelled.value("manifest_written", false) ||
        cancelled.at("uploaded") != 1 ||
        cancel_service.progress().at("status") != "cancelled" ||
        controlled->list("/memes").size() != 1 ||
        checkpoint.at("memes").size() != 1 ||
        controlled->atomic_writes < 1 || local_cleanup.at("ok") != false ||
        local_cleanup.at("error") != "sync_busy" ||
        cloud_cleanup.at("ok") != false ||
        cloud_cleanup.at("error") != "sync_busy" ||
        orphan_cleanup.at("ok") != false ||
        orphan_cleanup.at("error") != "sync_busy" ||
        cancel_database.count() != 3) {
        return 14;
    }
    if (cancel_service.cancel().value("requested", true)) {
        return 15;
    }
    controlled->hook = {};
    controlled->cancel_on_write = 0;
    controlled->meme_writes = 0;
    const auto resumed = cancel_service.push(false);
    if (resumed.value("cancelled", true) || resumed.at("uploaded") != 2 ||
        resumed.at("skipped") != 1 ||
        controlled->list("/memes").size() != 3 ||
        nlohmann::json::parse(controlled->read("/meme-index.json"))
                .at("memes")
                .size() != 3) {
        return 16;
    }
    if (!cancel_service.delete_all_local().at("ok") ||
        cancel_database.count() != 0) {
        return 18;
    }

    controlled->cancel_on_read = 2;
    controlled->meme_reads = 0;
    controlled->hook = [&] { cancel_service.cancel(); };
    const auto pull_cancelled = cancel_service.pull(false);
    if (!pull_cancelled.value("cancelled", false) ||
        pull_cancelled.at("downloaded") != 1 || cancel_database.count() != 1 ||
        cancel_service.progress().at("status") != "cancelled") {
        return 19;
    }
    controlled->cancel_on_read = 0;
    controlled->meme_reads = 0;
    controlled->hook = {};
    const auto pull_resumed = cancel_service.pull(false);
    if (pull_resumed.value("cancelled", true) ||
        pull_resumed.at("downloaded") != 2 ||
        pull_resumed.at("skipped") != 1 || cancel_database.count() != 3) {
        return 20;
    }

    const auto hostile_manifest = nlohmann::json{
        {"version", 3},
        {"memes", nlohmann::json::array({
                      {{"filename", "../escape.png"},
                       {"name", "Escape"},
                       {"sha256", ""},
                       {"file_size", 1}},
                  })},
    };
    const auto hostile_text = hostile_manifest.dump();
    controlled->write("/meme-index.json",
                      {hostile_text.begin(), hostile_text.end()});
    controlled->write("/memes/../escape.png", {'x'});
    bool hostile_rejected = false;
    try {
        cancel_service.pull(false);
    } catch (const std::exception&) {
        hostile_rejected = true;
    }
    if (!hostile_rejected ||
        std::filesystem::exists(cancel_root / L"escape.png")) {
        return 21;
    }

    const auto replacement_root = root / L"replacement";
    const auto replacement_cache = replacement_root / L"cache";
    std::filesystem::create_directories(replacement_cache);
    const auto replacement_file = replacement_cache / L"same.png";
    std::filesystem::copy_file(fixture_root / L"a.png", replacement_file);
    const auto original_bytes = read_bytes(replacement_file);
    ohmymeme::Database replacement_database(replacement_root / L"memes.db");
    replacement_database.add_meme("same.png", "old-hash", 4, 3,
                                  static_cast<long long>(original_bytes.size()),
                                  "image/png", "Original");
    ohmymeme::SettingsStore replacement_settings(replacement_root /
                                                  L"config.json");
    replacement_settings.update({{"sync_type", "memory"}});
    auto replacement_backend =
        std::make_shared<ohmymeme::MemorySyncBackend>();
    const auto replacement_manifest = nlohmann::json{
        {"version", 3},
        {"memes", nlohmann::json::array({
                      {{"filename", "same.png"},
                       {"name", "Replacement"},
                       {"sha256", "new-hash"},
                       {"file_size", 3}},
                  })},
        {"collections", nlohmann::json::array()},
    };
    const auto replacement_text = replacement_manifest.dump();
    replacement_backend->write(
        "/meme-index.json",
        {replacement_text.begin(), replacement_text.end()});
    replacement_backend->write("/memes/same.png", {'b', 'a', 'd'});
    ohmymeme::SyncService replacement_service(
        replacement_database, replacement_settings, replacement_cache,
        replacement_root / L"thumbnails",
        replacement_root / L"meme-index.json",
        [replacement_backend](const nlohmann::json&) {
            return replacement_backend;
        });
    bool replacement_failed = false;
    try {
        replacement_service.pull(false);
    } catch (const std::exception&) {
        replacement_failed = true;
    }
    if (!replacement_failed ||
        replacement_database.get_by_filename("same.png").is_null() ||
        !std::filesystem::is_regular_file(replacement_file) ||
        read_bytes(replacement_file) != original_bytes) {
        return 22;
    }

    ohmymeme::BridgeDispatcher cancel_bridge;
    ohmymeme::bind_sync_api(cancel_bridge, cancel_service, true, true);
    const auto idle_cancel = call(cancel_bridge, "cancel_sync").at("result");
    if (!idle_cancel.at("ok") || idle_cancel.at("requested") != false) {
        return 17;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
