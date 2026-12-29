#pragma once

#include "ohmymeme/meme_understanding_pipeline.h"

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <vector>

struct sqlite3;

namespace ohmymeme {

enum class EmbeddingModelStatus {
    missing,
    hash_error,
    dimension_mismatch,
    corrupt,
    ready,
    cancelled,
    error,
};

struct EmbeddingModelContract {
    std::string model_id;
    std::string revision;
    std::filesystem::path model_filename;
    std::filesystem::path vocab_filename;
    std::string model_url;
    std::string vocab_url;
    std::string model_sha256;
    std::string vocab_sha256;
    std::uintmax_t model_size = 0;
    std::uintmax_t vocab_size = 0;
    std::size_t dimension = 0;
};

struct RuntimeTextModelContract {
    std::string model_id;
    std::string revision;
    std::filesystem::path model_filename;
    std::filesystem::path vocab_filename;
    std::string model_url;
    std::string vocab_url;
    std::string model_sha256;
    std::string vocab_sha256;
    std::uintmax_t model_size = 0;
    std::uintmax_t vocab_size = 0;
    std::size_t dimension = 0;
    std::size_t maximum_tokens = 0;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
};

struct TextEmbeddingCallbacks {
    std::function<std::vector<float>(const std::wstring&)> embed_text;
    std::function<void()> release_runtime;
    std::function<std::string()> execution_provider;
    std::function<bool()> runtime_resident;
    std::function<RuntimeProviderDiagnostics()> provider_diagnostics;
};

enum class EmbeddingProvisionStatus {
    not_ready,
    downloading,
    validating,
    building,
    ready,
    error,
    cancelled,
};

struct EmbeddingProvisionProgress {
    EmbeddingProvisionStatus status = EmbeddingProvisionStatus::not_ready;
    std::uint64_t bytes_done = 0;
    std::uint64_t bytes_total = 0;
    std::string current_file;
    std::string error;
};

struct EmbeddingModelManagerCallbacks {
    std::function<bool(
        const std::string&, const std::filesystem::path&,
        const std::function<bool(std::uint64_t, std::uint64_t)>&)>
        download_file;
};

struct EmbeddingModelState {
    EmbeddingModelStatus status = EmbeddingModelStatus::missing;
    std::string model_id;
    std::string error;
};

struct EmbeddingRecord {
    long long meme_id = 0;
    std::string file_hash;
    std::vector<float> values;
};

struct EmbeddingSource {
    long long meme_id = 0;
    std::string file_hash;
    std::filesystem::path path;
};

struct EmbeddingMatch {
    long long meme_id = 0;
    float score = 0.0F;
};

struct MultimodalEmbeddingRecord {
    long long meme_id = 0;
    std::string file_hash;
    std::string build_version;
    std::string name_space;
    std::vector<float> values;
};

struct MultimodalBuildWorkItem {
    std::string build_version;
    long long meme_id = 0;
    std::string file_hash;
    std::string perception_json;
    std::vector<float> visual_values;
    bool requires_vlm = false;
    bool vlm_completed = false;
    std::string vlm_json;
    std::string completed_stage;
};

struct MultimodalBuildProgress {
    std::string stage;
    std::size_t phase_items_done = 0;
    std::size_t phase_items_total = 0;
    std::size_t qwen_required = 0;
    std::size_t qwen_completed = 0;
    std::string resource_state;
    std::string waiting_reason;
};

struct EmbeddingIndexCallbacks {
    std::function<std::size_t(const std::filesystem::path&,
                              const std::filesystem::path&)>
        probe_dimension;
    std::function<std::vector<float>(const std::filesystem::path&)>
        embed_image;
    std::function<std::vector<float>(const std::wstring&)> embed_text;
    std::function<void()> release_runtime;
    std::function<std::string()> execution_provider;
    std::function<bool()> runtime_resident;
};

// Returns the fixed Chinese-CLIP download and vector contract.
[[nodiscard]] EmbeddingModelContract default_embedding_model_contract();

// Returns the fixed BGE small Chinese INT8 runtime text contract.
[[nodiscard]] RuntimeTextModelContract default_runtime_text_model_contract();

[[nodiscard]] EmbeddingModelStatus validate_runtime_text_model_assets(
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract);

[[nodiscard]] bool provision_runtime_text_model_assets(
    const std::filesystem::path& packaged_directory,
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract);

// Returns a lowercase SHA-256 digest for in-memory bytes.
[[nodiscard]] std::string sha256_bytes(const std::string& value);

// Creates the ONNX Runtime Chinese-CLIP callbacks.
[[nodiscard]] EmbeddingIndexCallbacks create_onnxruntime_embedding_callbacks(
    const std::filesystem::path& model_directory,
    const EmbeddingModelContract& contract);

// Creates a lazily loaded BERT text embedding runtime with CLS pooling.
[[nodiscard]] TextEmbeddingCallbacks
create_onnxruntime_text_embedding_callbacks(
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract);

// Returns usable providers in runtime preference order from an ORT inventory.
[[nodiscard]] std::vector<std::string> preferred_execution_providers(
    const std::vector<std::string>& available_providers);

// Returns the ONNX Runtime providers exposed by the loaded local runtime.
[[nodiscard]] std::vector<std::string> available_execution_providers();

class EmbeddingModelManager {
public:
    EmbeddingModelManager(std::filesystem::path model_directory,
                          EmbeddingModelContract contract,
                          EmbeddingModelManagerCallbacks callbacks = {});
    ~EmbeddingModelManager();

    EmbeddingModelManager(const EmbeddingModelManager&) = delete;
    EmbeddingModelManager& operator=(const EmbeddingModelManager&) = delete;

    // Starts one model download when no operation is active.
    [[nodiscard]] bool start();

    // Requests cooperative cancellation.
    void cancel();

    // Waits for the active download thread.
    [[nodiscard]] bool wait(std::chrono::milliseconds timeout);

    // Returns a thread-safe progress snapshot.
    [[nodiscard]] EmbeddingProvisionProgress progress() const;

    // Removes fixed model assets and temporary downloads.
    void remove_assets();

private:
    void run();
    bool download_asset(const std::string& url,
                        const std::filesystem::path& temporary,
                        std::uint64_t base, std::uint64_t expected_size,
                        const std::string& name);

    std::filesystem::path model_directory_;
    EmbeddingModelContract contract_;
    EmbeddingModelManagerCallbacks callbacks_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
    std::atomic<bool> cancel_requested_{false};
    bool active_ = false;
    EmbeddingProvisionProgress progress_;
};

class EmbeddingIndex {
public:
    EmbeddingIndex(std::filesystem::path index_path,
                   std::filesystem::path model_directory,
                   EmbeddingModelContract contract,
                   EmbeddingIndexCallbacks callbacks,
                   std::size_t queue_capacity = 64);
    ~EmbeddingIndex();

    EmbeddingIndex(const EmbeddingIndex&) = delete;
    EmbeddingIndex& operator=(const EmbeddingIndex&) = delete;

    // Validates fixed assets and the runtime output dimension.
    [[nodiscard]] EmbeddingModelState validate_model();

    // Starts the bounded image-index worker after validation.
    void start();

    // Queues one image unless an identical hash is already indexed.
    [[nodiscard]] bool enqueue_image(EmbeddingSource source);

    // Waits until the bounded queue and active item are empty.
    [[nodiscard]] bool wait_for_idle(std::chrono::milliseconds timeout);

    // Drops queued items without interrupting the active image operation.
    void cancel_pending();

    // Stops and joins the worker.
    void stop();

    // Reads one persisted vector record.
    [[nodiscard]] std::optional<EmbeddingRecord> get(long long meme_id) const;

    // Removes one vector without touching the meme database or cache.
    void remove(long long meme_id);

    // Returns cosine-ranked semantic matches for transient input text.
    [[nodiscard]] std::vector<EmbeddingMatch> search_text(
        const std::wstring& text, std::size_t limit, float threshold) const;

    // Releases the optional inference session while retaining persisted vectors.
    void release_model_memory();

    // Flushes SQLite WAL records so a build snapshot can be copied safely.
    void checkpoint();

    // Returns the provider actually used by the runtime callbacks.
    [[nodiscard]] std::string execution_provider() const;
    [[nodiscard]] bool model_memory_resident() const;

    // Removes every vector for the current model.
    void clear();

private:
    void open_index();
    void ensure_model_version();
    void worker_loop();
    void upsert(const EmbeddingSource& source, std::vector<float> values);

    std::filesystem::path index_path_;
    std::filesystem::path model_directory_;
    EmbeddingModelContract contract_;
    EmbeddingIndexCallbacks callbacks_;
    std::size_t queue_capacity_ = 0;
    sqlite3* database_ = nullptr;
    mutable std::mutex database_mutex_;
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_changed_;
    std::condition_variable idle_changed_;
    std::queue<EmbeddingSource> queue_;
    std::thread worker_;
    bool running_ = false;
    bool stopping_ = false;
    bool active_ = false;
    EmbeddingModelState state_;
};

class RuntimeTextIndex {
public:
    RuntimeTextIndex(
        std::filesystem::path index_path, RuntimeTextModelContract contract,
        TextEmbeddingCallbacks callbacks);
    ~RuntimeTextIndex();

    RuntimeTextIndex(const RuntimeTextIndex&) = delete;
    RuntimeTextIndex& operator=(const RuntimeTextIndex&) = delete;

    void rebuild(
        const std::vector<std::pair<long long, std::wstring>>& documents);
    [[nodiscard]] std::vector<EmbeddingMatch> search(
        const std::wstring& text, std::size_t limit, float threshold) const;
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] const std::string& model_id() const;
    void release_model_memory();
    [[nodiscard]] std::string execution_provider() const;
    [[nodiscard]] bool model_memory_resident() const;
    [[nodiscard]] RuntimeProviderDiagnostics provider_diagnostics() const;

private:
    std::filesystem::path index_path_;
    RuntimeTextModelContract contract_;
    TextEmbeddingCallbacks callbacks_;
    sqlite3* database_ = nullptr;
    mutable std::mutex mutex_;
};

// Stores versioned multimodal vectors and switches complete builds atomically.
class MultimodalIndexStore {
public:
    explicit MultimodalIndexStore(std::filesystem::path index_path);
    ~MultimodalIndexStore();

    MultimodalIndexStore(const MultimodalIndexStore&) = delete;
    MultimodalIndexStore& operator=(const MultimodalIndexStore&) = delete;

    void begin_build(const std::string& build_version,
                     const std::string& pipeline_version,
                     const std::string& model_contract,
                     std::size_t expected_items = 0,
                     std::size_t expected_namespaces = 1,
                     const std::string& owner_nonce = {});
    void heartbeat(const std::string& build_version,
                   const std::string& owner_nonce);
    void heartbeat(const std::string& build_version,
                   const std::string& owner_nonce,
                   const MultimodalBuildProgress& progress);
    void stage_perception(const MultimodalBuildWorkItem& item);
    void stage_vlm(const std::string& build_version, long long meme_id,
                   const std::string& vlm_json);
    void stage_fusion_complete(const std::string& build_version,
                               long long meme_id);
    [[nodiscard]] std::optional<MultimodalBuildWorkItem> work_item(
        const std::string& build_version, long long meme_id) const;
    [[nodiscard]] std::optional<MultimodalBuildProgress> build_progress(
        const std::string& build_version) const;
    void stage(const MultimodalEmbeddingRecord& record);
    [[nodiscard]] bool publish(const std::string& build_version);
    void fail_build(const std::string& build_version,
                    const std::string& failure_reason);
    void cancel_build(const std::string& build_version);
    [[nodiscard]] std::string build_status(
        const std::string& build_version) const;
    [[nodiscard]] std::string build_failure_reason(
        const std::string& build_version) const;
    [[nodiscard]] std::string latest_build_status() const;
    [[nodiscard]] std::string active_version() const;
    [[nodiscard]] std::string active_pipeline_version() const;
    [[nodiscard]] std::string active_model_contract() const;
    [[nodiscard]] std::optional<MultimodalEmbeddingRecord> get(
        long long meme_id, const std::string& name_space) const;
    [[nodiscard]] std::vector<EmbeddingMatch> search(
        const std::vector<float>& query,
        const std::vector<std::string>& namespaces, std::size_t limit,
        float threshold) const;
    [[nodiscard]] std::vector<EmbeddingMatch> search_build(
        const std::string& build_version, const std::vector<float>& query,
        const std::vector<std::string>& namespaces, std::size_t limit,
        float threshold) const;
    void remove(long long meme_id);

private:
    std::filesystem::path index_path_;
    sqlite3* database_ = nullptr;
    mutable std::mutex mutex_;
};

struct SuggestionIndexStartRequest {
    bool rebuild = false;
    bool dirty = false;
    bool enabled = false;
    std::string state;
    bool has_active_version = false;
    bool has_runtime_text = false;
    bool keyword_version_match = true;
};

// Decides whether a suggestion index build should start or stay idle.
[[nodiscard]] bool should_start_suggestion_index_build(
    const SuggestionIndexStartRequest& request);

}  // namespace ohmymeme
