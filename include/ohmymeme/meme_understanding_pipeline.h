#pragma once

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ohmymeme {

struct ImageRegion {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

struct OcrLine {
    std::string text;
    float confidence = 0.0F;
    ImageRegion region;
};

struct OcrResult {
    std::vector<OcrLine> lines;
    float confidence = 0.0F;
    std::vector<float> embedding;
};

struct VisualUnderstanding {
    std::vector<std::string> labels;
    std::string description;
    float confidence = 0.0F;
    std::vector<float> embedding;
};

struct FrameSelection {
    std::vector<std::size_t> indices;
    std::size_t frame_count = 0;
    bool includes_difference_frame = false;
};

// Selects the first, last, uniformly sampled, and largest-difference frames.
[[nodiscard]] FrameSelection select_meme_key_frames(
    const std::filesystem::path& path, std::size_t maximum_frames = 5);

// Decides whether OCR and visual evidence require Qwen semantic analysis.
[[nodiscard]] bool requires_complex_understanding(
    const OcrResult& ocr, const VisualUnderstanding& visual);

struct SemanticDocument {
    std::string ocr_text;
    std::string visual_description;
    std::vector<std::string> actions;
    std::vector<std::string> emotions;
    std::vector<std::string> intents;
    std::string network_meaning;
    std::vector<std::string> contexts;
    std::vector<std::string> negative_contexts;
    std::vector<std::string> semantic_phrases;
    float confidence = 0.0F;
    std::vector<float> context_embedding;
    std::vector<float> fused_embedding;
};

void complete_semantic_defaults(SemanticDocument& document,
                                const OcrResult& ocr,
                                const VisualUnderstanding& visual);

struct MultimodalVectors {
    std::vector<float> ocr;
    std::vector<float> visual;
    std::vector<float> context;
    std::vector<float> fused;
};

struct SemanticFusionResult {
    SemanticDocument document;
    std::vector<float> ocr_embedding;
};

enum class IndexBuildStage {
    idle,
    downloading,
    perception,
    ocr,
    visual_encoding,
    complex_understanding,
    semantic_fusion,
    waiting_for_resources,
    quality_gate,
    publishing,
    ready,
    cancelled,
    error,
};

struct IndexBuildProgress {
    IndexBuildStage stage = IndexBuildStage::idle;
    std::size_t items_done = 0;
    std::size_t items_total = 0;
    std::size_t failures = 0;
    std::size_t phase_items_done = 0;
    std::size_t phase_items_total = 0;
    std::size_t qwen_required = 0;
    std::size_t qwen_completed = 0;
    std::uint64_t commit_available_bytes = 0;
    std::uint64_t commit_required_bytes = 0;
    std::uint64_t gpu_available_bytes = 0;
    std::uint64_t gpu_required_bytes = 0;
    std::uint32_t resource_retry_count = 0;
    std::string resource_state = "ready";
    std::string waiting_reason;
    double items_per_minute = 0.0;
    std::string execution_provider = "cpu";
    std::string current_file;
    std::string error;
    std::string build_load = "balanced";
    std::string quality_gate = "not_required";
    std::string quality_dataset_version;
    double recall_at_5 = 0.0;
    double mean_reciprocal_rank = 0.0;
    double false_trigger_rate = 0.0;
    bool models_resident = false;
};

struct RuntimeProviderDiagnostics {
    std::string provider = "unavailable";
    std::vector<std::string> fallbacks;
    std::string error;
};

struct MemeUnderstandingRequest {
    long long meme_id = 0;
    std::string file_hash;
    std::filesystem::path path;
    std::vector<std::size_t> frame_indices;
    bool animated = false;
};

struct MemeUnderstandingResult {
    bool ok = false;
    std::string cache_identity;
    SemanticDocument document;
    MultimodalVectors vectors;
    std::string failure_reason;
};

struct MemeUnderstandingProviders {
    std::function<FrameSelection(const std::filesystem::path&, std::size_t)>
        frames;
    std::function<OcrResult(const std::filesystem::path&,
                            const std::vector<std::size_t>&)>
        ocr;
    std::function<VisualUnderstanding(const std::filesystem::path&,
                                      const std::vector<std::size_t>&)>
        visual;
    std::function<SemanticDocument(const std::filesystem::path&,
                                   const OcrResult&,
                                   const VisualUnderstanding&)>
        vlm;
    std::function<SemanticFusionResult(const OcrResult&,
                                       const VisualUnderstanding&,
                                       const SemanticDocument&)>
        fuse;
    std::function<void()> release_models;
    std::function<bool()> cancelled;
};

// Classifies known VLM output and resource failures for runtime diagnostics.
[[nodiscard]] bool is_optional_vlm_failure(std::string_view reason);

// Coordinates optional offline OCR, visual, VLM, and semantic fusion providers.
class MemeUnderstandingPipeline {
public:
    MemeUnderstandingPipeline(std::string pipeline_version,
                              std::string model_contract,
                              MemeUnderstandingProviders providers);

    [[nodiscard]] MemeUnderstandingResult understand(
        const MemeUnderstandingRequest& request);
    [[nodiscard]] std::vector<MemeUnderstandingResult> understand_batch(
        const std::vector<MemeUnderstandingRequest>& requests,
        bool release_after = true);
    [[nodiscard]] IndexBuildProgress progress() const;
    void release_model_memory();

private:
    [[nodiscard]] MemeUnderstandingResult understand_one(
        const MemeUnderstandingRequest& request, bool release_after);

    std::string pipeline_version_;
    std::string model_contract_;
    MemeUnderstandingProviders providers_;
    mutable std::mutex mutex_;
    IndexBuildProgress progress_;
};

}  // namespace ohmymeme
