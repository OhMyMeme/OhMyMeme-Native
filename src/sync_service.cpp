#include "ohmymeme/sync_service.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/settings_api.h"
#include "ohmymeme/sync_transport.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>

namespace ohmymeme {
namespace {

constexpr std::size_t kMaxManifestBytes = 16ULL * 1024ULL * 1024ULL;
constexpr long long kMaxSyncFileBytes = 256LL * 1024LL * 1024LL;
constexpr long long kMaxSyncTotalBytes = 2LL * 1024LL * 1024LL * 1024LL;

std::string normalize_path(std::string value) {
    std::replace(value.begin(), value.end(), '\\', '/');
    while (value.size() > 1 && value.ends_with('/')) {
        value.pop_back();
    }
    if (value.empty() || value.front() != '/') {
        value.insert(value.begin(), '/');
    }
    return value;
}

std::string join_path(const std::string& root, const std::string& child) {
    auto result = normalize_path(root);
    if (result != "/") {
        result += '/';
    }
    result += child.starts_with('/') ? child.substr(1) : child;
    return normalize_path(result);
}

std::vector<unsigned char> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to read local sync file");
    }
    std::error_code error;
    const auto length = std::filesystem::file_size(path, error);
    if (error || length > (std::numeric_limits<std::size_t>::max)() ||
        length > static_cast<std::uintmax_t>(
                     (std::numeric_limits<std::streamsize>::max)())) {
        throw std::runtime_error("failed to size local sync file");
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
    if (!bytes.empty()) {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!input) {
            throw std::runtime_error("failed to read local sync file");
        }
    }
    return bytes;
}

bool is_safe_filename(const std::string& filename) {
    if (filename.empty() || filename == "." || filename == "..") {
        return false;
    }
    if (filename.front() == '/' || filename.front() == '\\' ||
        filename.find('/') != std::string::npos ||
        filename.find('\\') != std::string::npos ||
        filename.find(':') != std::string::npos) {
        return false;
    }
    return true;
}

std::filesystem::path safe_cache_path(
    const std::filesystem::path& cache_directory,
    const std::string& filename) {
    if (!is_safe_filename(filename)) {
        throw std::runtime_error("unsafe sync filename: " + filename);
    }
    const auto base = std::filesystem::absolute(cache_directory).lexically_normal();
    const auto candidate = (base / filename).lexically_normal();
    if (candidate.parent_path() != base) {
        throw std::runtime_error("sync path escapes cache directory: " + filename);
    }
    return candidate;
}

ImportOptions import_options(const nlohmann::json& settings) {
    const auto megabytes = settings.value("cache_max_size_mb", 500LL);
    if (megabytes <= 0) return {};
    return {static_cast<std::uint64_t>(megabytes) * 1024ULL * 1024ULL};
}

void write_file(const std::filesystem::path& path,
                const std::vector<unsigned char>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    if (!output) {
        throw std::runtime_error("failed to write local sync file");
    }
}

nlohmann::json parse_manifest(const std::vector<unsigned char>& bytes) {
    if (bytes.size() > kMaxManifestBytes) {
        throw std::runtime_error("remote manifest exceeds size limit");
    }
    try {
        return nlohmann::json::parse(bytes.begin(), bytes.end());
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string("remote manifest parse failed: ") +
                                 error.what());
    }
}

std::vector<std::string> string_array(const nlohmann::json& value) {
    std::vector<std::string> result;
    if (!value.is_array()) {
        return result;
    }
    for (const auto& item : value) {
        if (item.is_string()) {
            result.push_back(item.get<std::string>());
        }
    }
    return result;
}

std::map<std::string, nlohmann::json> index_memes(
    const nlohmann::json& manifest) {
    std::map<std::string, nlohmann::json> result;
    const auto memes = manifest.value("memes", nlohmann::json::array());
    if (!memes.is_array()) {
        throw std::runtime_error("remote manifest memes must be an array");
    }
    for (const auto& item : memes) {
        if (!item.is_object() || !item.contains("filename") ||
            !item.at("filename").is_string()) {
            throw std::runtime_error("remote manifest contains invalid filename");
        }
        const auto filename = item.at("filename").get<std::string>();
        if (!is_safe_filename(filename)) {
            throw std::runtime_error("unsafe sync filename: " + filename);
        }
        result[filename] = item;
    }
    return result;
}

nlohmann::json initial_state() {
    return {{"status", "idle"},
            {"direction", ""},
            {"progress", 0},
            {"files_done", 0},
            {"files_total", 0},
            {"bytes_done", 0},
            {"bytes_total", 0},
            {"current_file", ""},
            {"speed", 0},
            {"start_time", 0},
            {"results", nullptr},
            {"error", ""},
            {"failed_items", nlohmann::json::array()}};
}

void throw_if_cancelled(const SyncCancelCallback& cancelled) {
    if (cancelled && cancelled()) {
        throw SyncCancelledError();
    }
}

nlohmann::json filter_collections(
    const nlohmann::json& collections,
    const std::set<std::string>& confirmed_filenames) {
    nlohmann::json result = nlohmann::json::array();
    if (!collections.is_array()) {
        return result;
    }
    for (const auto& collection : collections) {
        if (!collection.is_object()) {
            continue;
        }
        auto filtered = collection;
        filtered["filenames"] = nlohmann::json::array();
        for (const auto& filename :
             collection.value("filenames", nlohmann::json::array())) {
            if (filename.is_string() &&
                confirmed_filenames.contains(filename.get<std::string>())) {
                filtered["filenames"].push_back(filename);
            }
        }
        filtered["children"] = filter_collections(
            collection.value("children", nlohmann::json::array()),
            confirmed_filenames);
        result.push_back(std::move(filtered));
    }
    return result;
}

nlohmann::json checkpoint_manifest(
    const nlohmann::json& local,
    const std::map<std::string, nlohmann::json>& confirmed) {
    auto result = local;
    result["memes"] = nlohmann::json::array();
    std::set<std::string> filenames;
    for (const auto& [filename, entry] : confirmed) {
        result["memes"].push_back(entry);
        filenames.insert(filename);
    }
    result["collections"] = filter_collections(
        local.value("collections", nlohmann::json::array()), filenames);
    return result;
}

class SyncRunScope {
public:
    SyncRunScope(std::atomic_bool& active, std::atomic_bool& cancelled)
        : active_(active), cancelled_(cancelled) {
        cancelled_ = false;
        active_ = true;
    }

    ~SyncRunScope() {
        active_ = false;
        cancelled_ = false;
    }

private:
    std::atomic_bool& active_;
    std::atomic_bool& cancelled_;
};

class BackendScope {
public:
    explicit BackendScope(std::shared_ptr<SyncBackend> backend)
        : backend_(std::move(backend)) {
        backend_->connect();
    }

    ~BackendScope() {
        try {
            backend_->close();
        } catch (...) {
        }
    }

private:
    std::shared_ptr<SyncBackend> backend_;
};

class ActiveBackendScope {
public:
    ActiveBackendScope(std::mutex& mutex,
                       std::weak_ptr<SyncBackend>& active_backend,
                       std::shared_ptr<SyncBackend> backend)
        : mutex_(mutex),
          active_backend_(active_backend),
          backend_(std::move(backend)) {
        std::lock_guard lock(mutex_);
        active_backend_ = backend_;
    }

    ~ActiveBackendScope() {
        std::lock_guard lock(mutex_);
        if (active_backend_.lock() == backend_) {
            active_backend_.reset();
        }
    }

private:
    std::mutex& mutex_;
    std::weak_ptr<SyncBackend>& active_backend_;
    std::shared_ptr<SyncBackend> backend_;
};

}  // namespace

SyncCancelledError::SyncCancelledError()
    : std::runtime_error("sync cancelled") {}

void SyncBackend::test_connection() {}

void SyncBackend::write_cancellable(
    const std::string& path, const std::vector<unsigned char>& bytes,
    const SyncCancelCallback& cancelled) {
    throw_if_cancelled(cancelled);
    write(path, bytes);
}

void SyncBackend::write_atomic(
    const std::string& path, const std::vector<unsigned char>& bytes,
    const SyncCancelCallback& cancelled) {
    throw_if_cancelled(cancelled);
    write(path, bytes);
}

std::vector<unsigned char> SyncBackend::read_cancellable(
    const std::string& path, const SyncCancelCallback& cancelled) {
    throw_if_cancelled(cancelled);
    return read(path);
}

void MemorySyncBackend::connect() {}

void MemorySyncBackend::ensure_directory(const std::string&) {}

void MemorySyncBackend::write(const std::string& path,
                              const std::vector<unsigned char>& bytes) {
    std::lock_guard lock(mutex_);
    files_[normalize_path(path)] = bytes;
}

std::vector<unsigned char> MemorySyncBackend::read(const std::string& path) {
    std::lock_guard lock(mutex_);
    const auto found = files_.find(normalize_path(path));
    if (found == files_.end()) {
        throw std::runtime_error("remote file not found");
    }
    return found->second;
}

bool MemorySyncBackend::exists(const std::string& path) {
    std::lock_guard lock(mutex_);
    return files_.contains(normalize_path(path));
}

bool MemorySyncBackend::remove(const std::string& path) {
    std::lock_guard lock(mutex_);
    return files_.erase(normalize_path(path)) > 0;
}

std::vector<std::string> MemorySyncBackend::list(const std::string& path) {
    std::lock_guard lock(mutex_);
    auto prefix = normalize_path(path);
    if (!prefix.ends_with('/')) {
        prefix += '/';
    }
    std::vector<std::string> result;
    for (const auto& [name, bytes] : files_) {
        static_cast<void>(bytes);
        if (!name.starts_with(prefix)) {
            continue;
        }
        const auto relative = name.substr(prefix.size());
        if (!relative.empty() && relative.find('/') == std::string::npos) {
            result.push_back(relative);
        }
    }
    return result;
}

void MemorySyncBackend::close() {}

SyncService::SyncService(Database& database, SettingsStore& settings,
                         std::filesystem::path cache_directory,
                         std::filesystem::path thumbnail_directory,
                         std::filesystem::path manifest_path,
                         SyncBackendFactory backend_factory)
    : database_(database),
      settings_(settings),
      cache_directory_(std::move(cache_directory)),
      thumbnail_directory_(std::move(thumbnail_directory)),
      manifest_path_(std::move(manifest_path)),
      backend_factory_(std::move(backend_factory)),
      state_(initial_state()) {}

std::shared_ptr<SyncBackend> SyncService::make_backend() const {
    if (!backend_factory_) {
        throw std::runtime_error("sync backend unavailable");
    }
    auto backend = backend_factory_(settings_.get());
    if (!backend) {
        throw std::runtime_error("No sync type configured");
    }
    return backend;
}

std::string SyncService::remote_root() const {
    const auto values = settings_.get();
    const auto type = values.value("sync_type", std::string());
    if (type == "ftp") {
        return values.value("ftp_path", std::string("/"));
    }
    if (type == "webdav") {
        return values.value("webdav_path", std::string());
    }
    return "/";
}

void SyncService::set_state(const nlohmann::json& values) {
    std::lock_guard lock(state_mutex_);
    for (const auto& [key, value] : values.items()) {
        state_[key] = value;
    }
}

nlohmann::json SyncService::progress() const {
    std::lock_guard lock(state_mutex_);
    auto result = state_;
    const auto start = result.value("start_time", 0LL);
    const auto status = result.value("status", std::string());
    if (start > 0 && (status == "uploading" || status == "downloading")) {
        const auto now = static_cast<long long>(GetTickCount64());
        const auto elapsed = (std::max)(1LL, now - start);
        const auto done = result.value("bytes_done", 0LL);
        const auto total = result.value("bytes_total", 0LL);
        result["speed"] = done * 1000 / elapsed;
        if (total > 0) {
            result["progress"] = (std::min)(99LL, done * 100 / total);
        }
    }
    return result;
}

nlohmann::json SyncService::push(std::optional<bool> delete_remote) {
    std::unique_lock run_lock(run_mutex_, std::try_to_lock);
    if (!run_lock.owns_lock()) {
        throw std::runtime_error("同步正在进行中");
    }
    SyncRunScope run_scope(sync_active_, cancel_requested_);
    const auto settings = settings_.get();
    write_diagnostic_log("sync", "sync push started");
    const bool should_delete =
        delete_remote.value_or(settings.value("sync_delete_remote", false));
    const auto local =
        build_manifest(database_, cache_directory_, manifest_path_);
    const auto local_index = index_memes(local);
    if (local_index.empty()) {
        throw std::runtime_error("local manifest is empty, nothing to push");
    }
    long long bytes_total = 0;
    for (const auto& [filename, entry] : local_index) {
        static_cast<void>(entry);
        std::error_code error;
        const auto size = std::filesystem::file_size(
            safe_cache_path(cache_directory_, filename), error);
        if (!error) {
            bytes_total += static_cast<long long>(size);
        }
    }
    {
        std::lock_guard lock(state_mutex_);
        state_ = initial_state();
    }
    set_state({{"status", "uploading"},
               {"direction", "upload"},
               {"files_total", local_index.size()},
               {"bytes_total", bytes_total},
               {"start_time", static_cast<long long>(GetTickCount64())}});
    auto backend = make_backend();
    const auto cancelled = [this] { return cancel_requested_.load(); };
    int uploaded = 0;
    int skipped = 0;
    int deleted = 0;
    long long bytes_done = 0;
    int files_done = 0;
    bool manifest_written = false;
    nlohmann::json checkpoint;
    try {
        ActiveBackendScope active_scope(active_backend_mutex_, active_backend_,
                                        backend);
        BackendScope scope(backend);
        const auto root = remote_root();
        const auto manifest_key = join_path(root, "meme-index.json");
        const auto meme_root = join_path(root, "memes");
        backend->ensure_directory(root);
        backend->ensure_directory(meme_root);
        nlohmann::json remote = {{"version", 3},
                                 {"memes", nlohmann::json::array()},
                                 {"collections", nlohmann::json::array()}};
        if (backend->exists(manifest_key)) {
            remote = parse_manifest(backend->read(manifest_key));
        }
        const auto remote_index = index_memes(remote);
        std::map<std::string, nlohmann::json> confirmed;
        for (const auto& [filename, entry] : remote_index) {
            if (backend->exists(join_path(meme_root, filename))) {
                confirmed[filename] = entry;
            }
        }
        const auto write_checkpoint = [&] {
            checkpoint = checkpoint_manifest(local, confirmed);
            const auto dumped = checkpoint.dump(2);
            backend->write_atomic(manifest_key,
                                  {dumped.begin(), dumped.end()}, {});
            manifest_written = true;
        };
        for (const auto& [filename, entry] : local_index) {
            throw_if_cancelled(cancelled);
            const auto remote_file = join_path(meme_root, filename);
            const auto found = remote_index.find(filename);
            const bool unchanged =
                found != remote_index.end() &&
                found->second.value("sha256", std::string()) ==
                    entry.value("sha256", std::string()) &&
                backend->exists(remote_file);
            if (unchanged) {
                ++skipped;
            } else {
                const auto bytes =
                    read_file(safe_cache_path(cache_directory_, filename));
                backend->write_cancellable(remote_file, bytes, cancelled);
                bytes_done += static_cast<long long>(bytes.size());
                ++uploaded;
            }
            confirmed[filename] = entry;
            ++files_done;
            set_state({{"files_done", files_done},
                       {"bytes_done", bytes_done},
                       {"current_file", filename}});
            write_checkpoint();
        }
        if (should_delete) {
            for (const auto& [filename, entry] : remote_index) {
                static_cast<void>(entry);
                throw_if_cancelled(cancelled);
                if (!local_index.contains(filename) &&
                    backend->remove(join_path(meme_root, filename))) {
                    ++deleted;
                    confirmed.erase(filename);
                    write_checkpoint();
                }
            }
        }
        write_checkpoint();
        nlohmann::json result = {{"uploaded", uploaded},
                                 {"skipped", skipped},
                                 {"errors", 0},
                                 {"deleted_remote", deleted},
                                 {"cancelled", false},
                                 {"manifest_written", manifest_written},
                                 {"failed_files", nlohmann::json::array()}};
        set_state({{"status", "done"},
                   {"progress", 100},
                   {"files_done", local_index.size()},
                   {"bytes_done", bytes_total},
                   {"results", result}});
        write_diagnostic_log(
            "sync", "sync push completed uploaded=" +
                        std::to_string(uploaded) + " skipped=" +
                        std::to_string(skipped));
        return result;
    } catch (const SyncCancelledError&) {
        try {
            if (!checkpoint.is_null()) {
                const auto dumped = checkpoint.dump(2);
                backend->write_atomic(
                    join_path(remote_root(), "meme-index.json"),
                    {dumped.begin(), dumped.end()}, {});
                manifest_written = true;
            }
        } catch (const std::exception& error) {
            write_diagnostic_log(
                "sync", "sync cancellation checkpoint failed: " +
                            std::string(error.what()),
                "error");
        }
        nlohmann::json result = {{"uploaded", uploaded},
                                 {"skipped", skipped},
                                 {"errors", 0},
                                 {"deleted_remote", deleted},
                                 {"cancelled", true},
                                 {"manifest_written", manifest_written},
                                 {"failed_files", nlohmann::json::array()}};
        set_state({{"status", "cancelled"}, {"results", result}});
        write_diagnostic_log("sync", "sync push cancelled");
        return result;
    } catch (const std::exception& error) {
        set_state({{"status", "error"}, {"error", error.what()}});
        write_diagnostic_log("sync", "sync push failed: " +
                                         std::string(error.what()),
                             "error");
        throw;
    }
}

void SyncService::apply_collections(
    const nlohmann::json& collections,
    const std::optional<long long>& parent_id) {
    if (!collections.is_array()) {
        return;
    }
    for (const auto& collection : collections) {
        if (!collection.is_object() || !collection.contains("name")) {
            continue;
        }
        const auto id = database_.create_collection(
            collection.at("name").get<std::string>(), parent_id);
        for (const auto& filename :
             collection.value("filenames", nlohmann::json::array())) {
            if (!filename.is_string()) {
                continue;
            }
            const auto row = database_.get_by_filename(
                filename.get<std::string>());
            if (!row.is_null()) {
                database_.add_to_collection(row.at("id"), id);
            }
        }
        apply_collections(
            collection.value("children", nlohmann::json::array()), id);
    }
}

nlohmann::json SyncService::pull(std::optional<bool> remove_local) {
    std::unique_lock run_lock(run_mutex_, std::try_to_lock);
    if (!run_lock.owns_lock()) {
        throw std::runtime_error("同步正在进行中");
    }
    SyncRunScope run_scope(sync_active_, cancel_requested_);
    const auto settings = settings_.get();
    write_diagnostic_log("sync", "sync pull started");
    const bool should_remove =
        remove_local.value_or(settings.value("sync_remove_local", false));
    auto backend = make_backend();
    const auto cancelled = [this] { return cancel_requested_.load(); };
    int downloaded = 0;
    int skipped = 0;
    long long bytes_done = 0;
    int files_done = 0;
    try {
        ActiveBackendScope active_scope(active_backend_mutex_, active_backend_,
                                        backend);
        BackendScope scope(backend);
        const auto root = remote_root();
        const auto manifest_key = join_path(root, "meme-index.json");
        const auto meme_root = join_path(root, "memes");
        if (!backend->exists(manifest_key)) {
            throw std::runtime_error("no remote manifest available");
        }
        const auto remote = parse_manifest(backend->read(manifest_key));
        const auto remote_index = index_memes(remote);
        const auto local =
            build_manifest(database_, cache_directory_, manifest_path_);
        const auto local_index = index_memes(local);
        long long bytes_total = 0;
        for (const auto& [filename, entry] : remote_index) {
            static_cast<void>(filename);
            if (!entry.contains("file_size") ||
                !entry.at("file_size").is_number_integer()) {
                throw std::runtime_error("remote manifest contains invalid file size");
            }
            const auto file_size = entry.at("file_size").get<long long>();
            if (file_size < 0 || file_size > kMaxSyncFileBytes ||
                bytes_total > kMaxSyncTotalBytes - file_size) {
                throw std::runtime_error("remote sync size limit exceeded");
            }
            bytes_total += file_size;
        }
        {
            std::lock_guard lock(state_mutex_);
            state_ = initial_state();
        }
        set_state({{"status", "downloading"},
                   {"direction", "download"},
                   {"files_total", remote_index.size()},
                   {"bytes_total", bytes_total},
                   {"start_time", static_cast<long long>(GetTickCount64())}});
        for (const auto& [filename, entry] : remote_index) {
            throw_if_cancelled(cancelled);
            const auto local_file = safe_cache_path(cache_directory_, filename);
            const auto found = local_index.find(filename);
            if (found != local_index.end() &&
                found->second.value("sha256", std::string()) ==
                    entry.value("sha256", std::string()) &&
                std::filesystem::is_regular_file(local_file)) {
                ++skipped;
            } else {
                const auto bytes = backend->read_cancellable(
                    join_path(meme_root, filename), cancelled);
                if (bytes.size() > static_cast<std::size_t>(kMaxSyncFileBytes)) {
                    throw std::runtime_error("remote sync file exceeds size limit");
                }
                throw_if_cancelled(cancelled);
                auto temporary = cache_directory_ /
                                 (L".remote-" +
                                  std::filesystem::path(filename).wstring() +
                                  L".tmp");
                write_file(temporary, bytes);
                const auto old = database_.get_by_filename(filename);
                const auto imported = import_meme_files_with_limits(
                    database_, cache_directory_,
                    {{temporary, entry.value("name", std::string())}},
                    std::nullopt, import_options(settings));
                std::error_code error;
                std::filesystem::remove(temporary, error);
                if (imported.at("imported") == 0 &&
                    imported.at("duplicates") == 0) {
                    throw std::runtime_error("remote image import failed: " +
                                             filename);
                }
                if (!old.is_null()) {
                    database_.delete_meme(old.at("id"));
                    std::filesystem::remove(local_file, error);
                }
                bytes_done += static_cast<long long>(bytes.size());
                ++downloaded;
            }
            const auto local_row = database_.get_by_filename(filename);
            const auto override = entry.value(
                "suggestion_override", nlohmann::json::object());
            if (!local_row.is_null() && override.is_object()) {
                database_.set_suggestion_override(
                    local_row.at("id").get<long long>(),
                    override.value("disabled", false),
                    string_array(override.value("trigger_phrases",
                                                nlohmann::json::array())),
                    string_array(override.value("excluded_phrases",
                                                nlohmann::json::array())),
                    string_array(override.value("contexts",
                                                nlohmann::json::array())));
            }
            ++files_done;
            set_state({{"files_done", files_done},
                       {"bytes_done", bytes_done},
                       {"current_file", filename}});
        }
        int removed = 0;
        if (should_remove) {
            for (const auto& [filename, entry] : local_index) {
                static_cast<void>(entry);
                if (remote_index.contains(filename)) {
                    continue;
                }
                const auto row = database_.get_by_filename(filename);
                if (!row.is_null()) {
                    database_.delete_meme(row.at("id"));
                }
                std::error_code error;
                if (std::filesystem::remove(
                        safe_cache_path(cache_directory_, filename), error)) {
                    ++removed;
                }
                std::filesystem::remove(thumbnail_directory_ / filename,
                                        error);
            }
        }
        apply_collections(
            remote.value("collections", nlohmann::json::array()),
            std::nullopt);
        build_manifest(database_, cache_directory_, manifest_path_);
        nlohmann::json result = {{"downloaded", downloaded},
                                 {"skipped", skipped},
                                 {"errors", 0},
                                 {"removed_local", removed},
                                 {"cancelled", false},
                                 {"manifest_written", false},
                                 {"failed_files", nlohmann::json::array()}};
        set_state({{"status", "done"},
                   {"progress", 100},
                   {"files_done", remote_index.size()},
                   {"bytes_done", bytes_total},
                   {"results", result}});
        write_diagnostic_log(
            "sync", "sync pull completed downloaded=" +
                        std::to_string(downloaded) + " skipped=" +
                        std::to_string(skipped));
        return result;
    } catch (const SyncCancelledError&) {
        nlohmann::json result = {{"downloaded", downloaded},
                                 {"skipped", skipped},
                                 {"errors", 0},
                                 {"removed_local", 0},
                                 {"cancelled", true},
                                 {"manifest_written", false},
                                 {"failed_files", nlohmann::json::array()}};
        set_state({{"status", "cancelled"}, {"results", result}});
        write_diagnostic_log("sync", "sync pull cancelled");
        return result;
    } catch (const std::exception& error) {
        set_state({{"status", "error"}, {"error", error.what()}});
        write_diagnostic_log("sync", "sync pull failed: " +
                                         std::string(error.what()),
                             "error");
        throw;
    }
}

nlohmann::json SyncService::cancel() {
    if (!sync_active_.load()) {
        return {{"ok", true}, {"requested", false}};
    }
    cancel_requested_ = true;
    set_state({{"status", "cancelling"}});
    std::shared_ptr<SyncBackend> backend;
    {
        std::lock_guard lock(active_backend_mutex_);
        backend = active_backend_.lock();
    }
    if (backend) {
        try {
            backend->close();
        } catch (...) {
        }
    }
    return {{"ok", true}, {"requested", true}};
}

std::string SyncService::test() {
    try {
        auto backend = make_backend();
        BackendScope scope(backend);
        backend->test_connection();
        return "ok";
    } catch (const std::exception& error) {
        return error.what();
    }
}

nlohmann::json SyncService::delete_all_local() {
    std::unique_lock run_lock(run_mutex_, std::try_to_lock);
    if (!run_lock.owns_lock()) {
        return {{"ok", false}, {"error", "sync_busy"}};
    }
    try {
        database_.delete_all();
        std::error_code error;
        for (const auto& directory : {cache_directory_, thumbnail_directory_}) {
            if (!std::filesystem::exists(directory)) {
                continue;
            }
            for (const auto& entry :
                 std::filesystem::directory_iterator(directory)) {
                if (entry.is_regular_file()) {
                    std::filesystem::remove(entry.path(), error);
                }
            }
        }
        build_manifest(database_, cache_directory_, manifest_path_);
        return {{"ok", true}};
    } catch (const std::exception& error) {
        return {{"ok", false}, {"error", error.what()}};
    }
}

nlohmann::json SyncService::delete_all_remote() {
    std::unique_lock run_lock(run_mutex_, std::try_to_lock);
    if (!run_lock.owns_lock()) {
        return {{"ok", false}, {"error", "sync_busy"}};
    }
    try {
        auto backend = make_backend();
        BackendScope scope(backend);
        const auto root = remote_root();
        const auto meme_root = join_path(root, "memes");
        int deleted = 0;
        for (const auto& filename : backend->list(meme_root)) {
            if (backend->remove(join_path(meme_root, filename))) {
                ++deleted;
            }
        }
        backend->remove(join_path(root, "meme-index.json"));
        return {{"ok", true}, {"deleted", deleted}};
    } catch (const std::exception& error) {
        return {{"ok", false}, {"error", error.what()}};
    }
}

nlohmann::json SyncService::remote_orphans(bool remove_files) {
    std::unique_lock run_lock(run_mutex_, std::try_to_lock);
    if (!run_lock.owns_lock()) {
        return {{"ok", false}, {"error", "sync_busy"}};
    }
    try {
        auto backend = make_backend();
        BackendScope scope(backend);
        const auto root = remote_root();
        const auto manifest_key = join_path(root, "meme-index.json");
        const auto meme_root = join_path(root, "memes");
        const auto remote = backend->exists(manifest_key)
                                ? parse_manifest(backend->read(manifest_key))
                                : nlohmann::json{{"memes",
                                                  nlohmann::json::array()}};
        const auto index = index_memes(remote);
        nlohmann::json orphans = nlohmann::json::array();
        int removed = 0;
        for (const auto& filename : backend->list(meme_root)) {
            if (index.contains(filename)) {
                continue;
            }
            orphans.push_back(filename);
            if (remove_files &&
                backend->remove(join_path(meme_root, filename))) {
                ++removed;
            }
        }
        return {{"ok", true}, {"orphans", orphans}, {"removed", removed}};
    } catch (const std::exception& error) {
        return {{"ok", false}, {"error", error.what()}};
    }
}

nlohmann::json SyncService::check_status() {
    try {
        auto backend = make_backend();
        BackendScope scope(backend);
        const auto manifest_key = join_path(remote_root(), "meme-index.json");
        if (!backend->exists(manifest_key)) {
            return {{"ok", false}, {"error", "无法获取远端索引"}};
        }
        const auto remote = index_memes(
            parse_manifest(backend->read(manifest_key)));
        const auto local = index_memes(
            build_manifest(database_, cache_directory_, manifest_path_));
        int local_extra = 0;
        int local_missing = 0;
        for (const auto& [filename, entry] : local) {
            static_cast<void>(entry);
            local_extra += remote.contains(filename) ? 0 : 1;
        }
        for (const auto& [filename, entry] : remote) {
            static_cast<void>(entry);
            local_missing += local.contains(filename) ? 0 : 1;
        }
        nlohmann::json result = {{"ok", true},
                                 {"synced", local_extra == 0 &&
                                                local_missing == 0},
                                 {"local_count", local.size()},
                                 {"remote_count", remote.size()}};
        if (local_extra != 0 || local_missing != 0) {
            result["local_extra"] = local_extra;
            result["local_missing"] = local_missing;
        }
        return result;
    } catch (const std::exception& error) {
        return {{"ok", false}, {"error", error.what()}};
    }
}

nlohmann::json SyncService::run_auto_sync() {
    nlohmann::json result =
        {{"fetched", false}, {"synced", false}, {"error", ""}};
    const auto settings = settings_.get();
    if (settings.value("sync_type", std::string()).empty()) {
        return result;
    }
    try {
        if (settings.value("sync_auto_fetch_index", false)) {
            result["fetched"] = check_status().value("ok", false);
        }
        if (settings.value("sync_auto_sync", false)) {
            result["synced"] = pull().value("downloaded", 0) > 0;
        }
    } catch (const std::exception& error) {
        result["error"] = error.what();
    }
    return result;
}

std::shared_ptr<SyncBackend> create_configured_sync_backend(
    const nlohmann::json& settings) {
    if (settings.value("sync_type", std::string()) == "memory") {
        static auto backend = std::make_shared<MemorySyncBackend>();
        return backend;
    }
    return create_sync_transport(settings);
}

void bind_sync_api(BridgeDispatcher& bridge, SyncService& service,
                   bool include_main_methods, bool include_settings_methods,
                   const SyncApiCallbacks& callbacks) {
    bridge.bind("get_sync_progress", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "get_sync_progress takes no arguments");
        }
        return service.progress();
    });
    bridge.bind("cancel_sync", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("cancel_sync takes no arguments");
        }
        return service.cancel();
    });
    bridge.bind("sync_push", [&service](const auto& args) {
        if (args.size() > 1 ||
            (!args.empty() && !args.at(0).is_boolean() &&
             !args.at(0).is_null())) {
            throw std::invalid_argument("sync_push has invalid arguments");
        }
        try {
            auto result = service.push(
                args.empty() || args.at(0).is_null()
                    ? std::optional<bool>{}
                    : std::optional<bool>{args.at(0).get<bool>()});
            result["ok"] = true;
            return result;
        } catch (const std::exception& error) {
            return nlohmann::json{{"ok", false},
                                  {"error", error.what()},
                                  {"failed_files",
                                   service.progress().value(
                                       "failed_items",
                                       nlohmann::json::array())}};
        }
    });
    bridge.bind("sync_pull", [&service, callbacks,
                              include_settings_methods](const auto& args) {
        if (args.size() > 1 ||
            (!args.empty() && !args.at(0).is_boolean() &&
             !args.at(0).is_null())) {
            throw std::invalid_argument("sync_pull has invalid arguments");
        }
        try {
            auto result = service.pull(
                args.empty() || args.at(0).is_null()
                    ? std::optional<bool>{}
                    : std::optional<bool>{args.at(0).get<bool>()});
            result["ok"] = true;
            if (include_settings_methods && callbacks.refresh_main) {
                callbacks.refresh_main();
            }
            return result;
        } catch (const std::exception& error) {
            return nlohmann::json{{"ok", false},
                                  {"error", error.what()},
                                  {"failed_files",
                                   service.progress().value(
                                       "failed_items",
                                       nlohmann::json::array())}};
        }
    });
    bridge.bind("sync_test", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("sync_test takes no arguments");
        }
        return nlohmann::json(service.test());
    });
    if (include_main_methods) {
        bridge.bind("run_auto_sync", [&service](const auto& args) {
            if (!args.empty()) {
                throw std::invalid_argument(
                    "run_auto_sync takes no arguments");
            }
            return service.run_auto_sync();
        });
    }
    if (!include_settings_methods) {
        return;
    }
    bridge.bind("delete_all_local", [&service, callbacks](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "delete_all_local takes no arguments");
        }
        auto result = service.delete_all_local();
        if (result.value("ok", false) && callbacks.refresh_main) {
            callbacks.refresh_main();
        }
        return result;
    });
    bridge.bind("delete_all_cloud", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "delete_all_cloud takes no arguments");
        }
        return service.delete_all_remote();
    });
    bridge.bind("get_remote_orphans", [&service](const auto& args) {
        if (args.size() > 1 ||
            (!args.empty() && !args.at(0).is_boolean())) {
            throw std::invalid_argument(
                "get_remote_orphans has invalid arguments");
        }
        return service.remote_orphans(!args.empty() && args.at(0).get<bool>());
    });
    bridge.bind("check_sync_status", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "check_sync_status takes no arguments");
        }
        return service.check_status();
    });
}

}  // namespace ohmymeme
