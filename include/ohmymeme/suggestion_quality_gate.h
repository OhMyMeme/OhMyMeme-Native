#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

struct SuggestionQualitySample {
    std::wstring phrase;
    std::vector<long long> expected_meme_ids;
    bool expect_empty = false;
};

struct SuggestionQualityDataset {
    std::string version;
    std::vector<SuggestionQualitySample> samples;
};

struct SuggestionQualityMetrics {
    std::size_t relevant_samples = 0;
    std::size_t empty_samples = 0;
    double recall_at_5 = 0.0;
    double mean_reciprocal_rank = 0.0;
    double false_trigger_rate = 0.0;
};

struct SuggestionQualityThresholds {
    double minimum_recall_at_5 = 0.60;
    double minimum_mrr = 0.45;
    double maximum_false_trigger_rate = 0.10;
    double minimum_recall_improvement = 0.02;
    double minimum_mrr_improvement = 0.02;
};

struct SuggestionQualityDecision {
    bool accepted = false;
    std::string reason;
};

using SuggestionQualityQuery =
    std::function<std::vector<long long>(const std::wstring&)>;

// Loads a local authorized quality dataset without network access.
[[nodiscard]] SuggestionQualityDataset load_suggestion_quality_dataset(
    const std::filesystem::path& path);

// Calculates Recall@5, MRR, and empty-intent false-trigger rate.
[[nodiscard]] SuggestionQualityMetrics evaluate_suggestion_quality(
    const std::vector<SuggestionQualitySample>& samples,
    const SuggestionQualityQuery& query);

// Requires absolute quality and a measurable improvement over the active index.
[[nodiscard]] SuggestionQualityDecision decide_suggestion_quality(
    const SuggestionQualityMetrics& baseline,
    const SuggestionQualityMetrics& candidate,
    const SuggestionQualityThresholds& thresholds = {});

}  // namespace ohmymeme
