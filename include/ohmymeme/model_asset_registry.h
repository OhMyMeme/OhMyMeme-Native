#pragma once

#include <cstdint>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ohmymeme {

enum class ModelAssetRegistryStatus {
    not_configured,
    invalid,
    ready,
};

struct ModelAssetFile {
    std::filesystem::path path;
    std::string url;
    std::uint64_t size = 0;
    std::string sha256;
};

struct ModelAssetContract {
    std::string role;
    std::string model_id;
    std::string revision;
    std::string source_url;
    std::string license;
    std::string quantization;
    std::vector<ModelAssetFile> files;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::vector<std::string> providers;
};

struct ModelAssetRegistry {
    int schema_version = 0;
    std::string pipeline_version;
    std::vector<ModelAssetContract> models;
    std::uint64_t total_declared_size = 0;
    std::string model_contract;
};

struct ModelAssetRegistryResult {
    ModelAssetRegistryStatus status =
        ModelAssetRegistryStatus::not_configured;
    ModelAssetRegistry registry;
    std::string error = "MODEL_ASSET_NOT_CONFIGURED";
};

enum class ModelAssetValidationStatus {
    missing,
    size_mismatch,
    hash_mismatch,
    ready,
};

struct ModelAssetValidationResult {
    ModelAssetValidationStatus status = ModelAssetValidationStatus::missing;
    std::string error = "MODEL_ASSET_FILE_MISSING";
    std::filesystem::path file;
};

using ModelAssetValidator = std::function<ModelAssetValidationResult(
    const std::filesystem::path&, const ModelAssetRegistry&)>;

// Caches an explicit full model validation for cheap status queries.
class ModelAssetValidationCache {
public:
    explicit ModelAssetValidationCache(ModelAssetValidator validator = {});

    [[nodiscard]] ModelAssetValidationResult refresh(
        const std::filesystem::path& model_root,
        const ModelAssetRegistry& registry);
    [[nodiscard]] ModelAssetValidationResult snapshot() const;
    void invalidate();

private:
    ModelAssetValidator validator_;
    mutable std::mutex mutex_;
    ModelAssetValidationResult result_;
    bool valid_ = false;
};

struct ModelAssetActivationDecision {
    bool may_publish = false;
    std::string error;
};

struct ModelIndexBuildPlan {
    bool build_legacy = true;
    bool build_multimodal = false;
    std::string multimodal_status;
};

// Loads and validates the pinned local multimodal model manifest.
[[nodiscard]] ModelAssetRegistryResult load_model_asset_registry(
    const std::filesystem::path& manifest_path);

// Validates and atomically publishes a packaged registry into the user model root.
[[nodiscard]] ModelAssetRegistryResult publish_model_asset_registry(
    const std::filesystem::path& packaged_manifest,
    const std::filesystem::path& user_manifest);

// Verifies every pinned model file before a provider may create a session.
[[nodiscard]] ModelAssetValidationResult validate_model_assets(
    const std::filesystem::path& model_root,
    const ModelAssetRegistry& registry);

// Allows publication only after both assets and their real providers are ready.
[[nodiscard]] ModelAssetActivationDecision evaluate_model_asset_activation(
    ModelAssetRegistryStatus registry_status,
    ModelAssetValidationStatus validation_status, bool providers_configured);

// Keeps the legacy service available while fail-closing multimodal publication.
[[nodiscard]] ModelIndexBuildPlan plan_model_index_build(
    ModelAssetRegistryStatus registry_status,
    ModelAssetValidationStatus validation_status, bool providers_configured);

enum class ModelAssetProvisionStatus {
    not_ready,
    downloading,
    validating,
    ready,
    error,
    cancelled,
};

struct ModelAssetProvisionProgress {
    ModelAssetProvisionStatus status = ModelAssetProvisionStatus::not_ready;
    std::uint64_t bytes_done = 0;
    std::uint64_t bytes_total = 0;
    std::string current_file;
    std::string error;
};

using ModelAssetDownload = std::function<bool(
    const std::string&, const std::filesystem::path&,
    const std::function<bool(std::uint64_t, std::uint64_t)>&)>;

// Downloads a validated registry into atomic local model files.
class ModelAssetProvisioner {
public:
    ModelAssetProvisioner(std::filesystem::path model_root,
                          ModelAssetRegistry registry,
                          ModelAssetDownload download = {});
    ~ModelAssetProvisioner();

    ModelAssetProvisioner(const ModelAssetProvisioner&) = delete;
    ModelAssetProvisioner& operator=(const ModelAssetProvisioner&) = delete;

    [[nodiscard]] bool start();
    void cancel();
    [[nodiscard]] bool wait(std::chrono::milliseconds timeout);
    [[nodiscard]] ModelAssetProvisionProgress progress() const;
    void remove_assets();

private:
    void run();

    std::filesystem::path model_root_;
    ModelAssetRegistry registry_;
    ModelAssetDownload download_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
    std::atomic<bool> cancel_requested_{false};
    bool active_ = false;
    ModelAssetProvisionProgress progress_;
};

}  // namespace ohmymeme
