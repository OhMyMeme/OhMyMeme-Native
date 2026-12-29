#pragma once

#include "ohmymeme/meme_understanding_pipeline.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ohmymeme {

struct OcrRuntimeContract {
  std::filesystem::path detection_model;
  std::filesystem::path recognition_model;
  std::filesystem::path recognition_dictionary;
};

struct VisualRuntimeContract {
  std::filesystem::path model;
  std::filesystem::path labels;
  std::string labels_sha256;
  std::size_t dimension = 0;
};

struct QwenVlRuntimeContract {
  std::filesystem::path model_directory;
  struct GenerationPolicy {
    std::size_t sequence_cap = 16384;
    std::size_t new_token_budget = 256;
  } generation;
};

struct VisualLabelVector {
  std::string category;
  std::string label;
  std::vector<float> values;
};

struct OcrDetectionMap {
  std::size_t width = 0;
  std::size_t height = 0;
  std::vector<float> probabilities;
};

// Extracts bounded axis-aligned text regions from one DB probability map.
[[nodiscard]] std::vector<ImageRegion>
extract_ocr_regions(const OcrDetectionMap &map, int source_width,
                    int source_height, float threshold = 0.3F,
                    float box_threshold = 0.6F);

// Decodes one PP-OCR CTC output using the published recognition dictionary.
[[nodiscard]] OcrLine decode_ocr_ctc(const std::vector<float> &logits,
                                     std::size_t time_steps,
                                     std::size_t class_count,
                                     const std::vector<std::string> &dictionary,
                                     ImageRegion region);

// Returns the strongest normalized labels without crossing category bounds.
[[nodiscard]] std::vector<std::pair<std::string, float>>
rank_visual_labels(const std::vector<float> &image_embedding,
                   const std::vector<VisualLabelVector> &labels,
                   float threshold = 0.18F,
                   std::size_t maximum_per_category = 2);

// Parses one complete, non-placeholder VLM semantic JSON document.
[[nodiscard]] std::optional<SemanticDocument>
parse_vlm_semantic_document(std::string_view generated_text);

struct QwenGenerationLimits {
  std::size_t max_length = 0;
  std::size_t hard_abort_length = 0;
};

struct QwenCudaProviderOptions {
  std::string arena_extend_strategy;
  std::string gpu_mem_limit;
  std::string cudnn_conv_use_max_workspace;
};

// Produces the exact GenAI length limits for one measured prompt.
[[nodiscard]] QwenGenerationLimits
qwen_generation_limits(std::size_t prompt_tokens,
                       QwenVlRuntimeContract::GenerationPolicy policy = {});

// Caps Qwen generation so image prompts around 2113 tokens can still decode.
[[nodiscard]] std::size_t qwen_generation_max_length(std::size_t prompt_tokens);

// Returns false when the prompt already fills the sequence cap.
[[nodiscard]] bool qwen_prompt_has_generation_room(std::size_t prompt_tokens);

// Maps GenAI length overflows onto the optional vlm_input_too_long failure.
[[nodiscard]] std::string classify_vlm_runtime_error(std::string_view message);

// Returns true for CUDA/cuDNN inference failures that permit CPU retry.
[[nodiscard]] bool is_visual_cuda_runtime_failure(std::string_view message);

// Returns GenAI CUDA options in the integer format required by its parser.
[[nodiscard]] QwenCudaProviderOptions
qwen_cuda_provider_options(std::uint64_t gpu_mem_limit);

class OcrRuntime {
public:
  explicit OcrRuntime(OcrRuntimeContract contract);
  ~OcrRuntime();

  OcrRuntime(const OcrRuntime &) = delete;
  OcrRuntime &operator=(const OcrRuntime &) = delete;

  [[nodiscard]] OcrResult
  recognize(const std::filesystem::path &path,
            const std::vector<std::size_t> &frame_indices);
  [[nodiscard]] std::string execution_provider() const;
  [[nodiscard]] RuntimeProviderDiagnostics provider_diagnostics() const;
  [[nodiscard]] RuntimeProviderDiagnostics
  detection_provider_diagnostics() const;
  [[nodiscard]] RuntimeProviderDiagnostics
  recognition_provider_diagnostics() const;

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

class VisualRuntime {
public:
  explicit VisualRuntime(VisualRuntimeContract contract);
  ~VisualRuntime();

  VisualRuntime(const VisualRuntime &) = delete;
  VisualRuntime &operator=(const VisualRuntime &) = delete;

  [[nodiscard]] VisualUnderstanding
  understand(const std::filesystem::path &path,
             const std::vector<std::size_t> &frame_indices);
  [[nodiscard]] std::string execution_provider() const;
  [[nodiscard]] RuntimeProviderDiagnostics provider_diagnostics() const;
  // Releases the current session and recreates the visual model on CPU.
  void force_cpu();

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

class QwenVlRuntime {
public:
  explicit QwenVlRuntime(QwenVlRuntimeContract contract);
  ~QwenVlRuntime();

  QwenVlRuntime(const QwenVlRuntime &) = delete;
  QwenVlRuntime &operator=(const QwenVlRuntime &) = delete;

  [[nodiscard]] SemanticDocument understand(const std::filesystem::path &path,
                                            const OcrResult &ocr,
                                            const VisualUnderstanding &visual);
  [[nodiscard]] bool models_resident() const;
  [[nodiscard]] std::string execution_provider() const;
  [[nodiscard]] RuntimeProviderDiagnostics provider_diagnostics() const;
  void release();

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace ohmymeme
