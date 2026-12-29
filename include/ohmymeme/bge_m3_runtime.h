#pragma once

#include "ohmymeme/meme_understanding_pipeline.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ohmymeme {

struct BgeM3RuntimeContract {
    std::filesystem::path model;
    std::filesystem::path tokenizer;
    std::size_t dimension = 1024;
    std::size_t maximum_tokens = 512;
};

struct BgeM3RuntimeCallbacks {
    std::function<bool()> load;
    std::function<std::vector<float>(const std::vector<std::int64_t>&,
                                     const std::vector<std::int64_t>&)>
        infer;
    std::function<void()> release;
    std::function<std::string()> execution_provider;
};

using BgeM3FusionResult = SemanticFusionResult;

// Tokenizes UTF-8 text with the pinned XLM-R Unigram tokenizer contract.
class BgeM3Tokenizer {
public:
    explicit BgeM3Tokenizer(std::filesystem::path tokenizer,
                            std::size_t maximum_tokens = 512);

    [[nodiscard]] std::vector<std::int64_t> encode(
        std::string_view text) const;
    [[nodiscard]] std::int64_t bos_id() const;
    [[nodiscard]] std::int64_t pad_id() const;
    [[nodiscard]] std::int64_t eos_id() const;
    [[nodiscard]] std::int64_t unk_id() const;
    [[nodiscard]] std::int64_t mask_id() const;

private:
    struct Piece {
        std::string text;
        float score = 0.0F;
        std::int64_t id = 0;
    };
    std::unordered_map<std::string, Piece> vocabulary_;
    std::size_t maximum_tokens_ = 0;
};

// Lazily embeds and fuses semantic evidence using the pinned BGE-M3 model.
class BgeM3Runtime {
public:
    explicit BgeM3Runtime(BgeM3RuntimeContract contract,
                          BgeM3RuntimeCallbacks callbacks = {});
    ~BgeM3Runtime();

    BgeM3Runtime(const BgeM3Runtime&) = delete;
    BgeM3Runtime& operator=(const BgeM3Runtime&) = delete;

    [[nodiscard]] std::vector<float> embed(std::string_view text);
    [[nodiscard]] BgeM3FusionResult fuse(
        const OcrResult& ocr, const VisualUnderstanding& visual,
        const SemanticDocument& detailed);
    [[nodiscard]] bool resident() const;
    [[nodiscard]] std::string execution_provider() const;
    [[nodiscard]] RuntimeProviderDiagnostics provider_diagnostics() const;
    void release();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ohmymeme
