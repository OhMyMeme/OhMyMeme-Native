#include "ohmymeme/suggestion_quality_gate.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

#include <nlohmann/json.hpp>
#include <windows.h>

namespace ohmymeme {
namespace {

std::wstring widen_utf8(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          value.data(),
                                          static_cast<int>(value.size()),
                                          nullptr, 0);
    if (size <= 0) {
        throw std::runtime_error("quality_dataset_invalid_utf8");
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), result.data(),
                            size) != size) {
        throw std::runtime_error("quality_dataset_invalid_utf8");
    }
    return result;
}

}  // namespace

SuggestionQualityDataset load_suggestion_quality_dataset(
    const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("quality_dataset_missing");
    }
    nlohmann::json document;
    try {
        input >> document;
    } catch (...) {
        throw std::runtime_error("quality_dataset_invalid_json");
    }
    if (!document.is_object() ||
        !document.value("version", std::string()).size() ||
        !document.contains("samples") || !document.at("samples").is_array() ||
        document.at("samples").empty()) {
        throw std::runtime_error("quality_dataset_invalid_contract");
    }

    SuggestionQualityDataset dataset;
    dataset.version = document.at("version").get<std::string>();
    for (const auto& item : document.at("samples")) {
        if (!item.is_object() || !item.contains("phrase") ||
            !item.at("phrase").is_string()) {
            throw std::runtime_error("quality_dataset_invalid_sample");
        }
        SuggestionQualitySample sample;
        sample.phrase = widen_utf8(item.at("phrase").get<std::string>());
        sample.expect_empty = item.value("expect_empty", false);
        if (item.contains("expected_meme_ids")) {
            if (!item.at("expected_meme_ids").is_array()) {
                throw std::runtime_error("quality_dataset_invalid_sample");
            }
            for (const auto& id : item.at("expected_meme_ids")) {
                if (!id.is_number_integer() || id.get<long long>() <= 0) {
                    throw std::runtime_error("quality_dataset_invalid_sample");
                }
                sample.expected_meme_ids.push_back(id.get<long long>());
            }
        }
        if (sample.phrase.empty() ||
            (sample.expect_empty != sample.expected_meme_ids.empty())) {
            throw std::runtime_error("quality_dataset_invalid_sample");
        }
        dataset.samples.push_back(std::move(sample));
    }
    return dataset;
}

SuggestionQualityMetrics evaluate_suggestion_quality(
    const std::vector<SuggestionQualitySample>& samples,
    const SuggestionQualityQuery& query) {
    SuggestionQualityMetrics metrics;
    double recall_sum = 0.0;
    double reciprocal_rank_sum = 0.0;
    std::size_t false_triggers = 0;
    for (const auto& sample : samples) {
        auto results = query ? query(sample.phrase) : std::vector<long long>{};
        if (results.size() > 5) {
            results.resize(5);
        }
        if (sample.expect_empty) {
            ++metrics.empty_samples;
            if (!results.empty()) {
                ++false_triggers;
            }
            continue;
        }
        ++metrics.relevant_samples;
        const std::unordered_set<long long> expected(
            sample.expected_meme_ids.begin(), sample.expected_meme_ids.end());
        std::size_t first_rank = 0;
        for (std::size_t index = 0; index < results.size(); ++index) {
            if (expected.contains(results[index])) {
                if (first_rank == 0) {
                    first_rank = index + 1;
                }
            }
        }
        recall_sum += first_rank > 0 ? 1.0 : 0.0;
        if (first_rank > 0) {
            reciprocal_rank_sum += 1.0 / static_cast<double>(first_rank);
        }
    }
    if (metrics.relevant_samples > 0) {
        metrics.recall_at_5 =
            recall_sum / static_cast<double>(metrics.relevant_samples);
        metrics.mean_reciprocal_rank = reciprocal_rank_sum /
                                       static_cast<double>(metrics.relevant_samples);
    }
    if (metrics.empty_samples > 0) {
        metrics.false_trigger_rate =
            static_cast<double>(false_triggers) /
            static_cast<double>(metrics.empty_samples);
    }
    return metrics;
}

SuggestionQualityDecision decide_suggestion_quality(
    const SuggestionQualityMetrics& baseline,
    const SuggestionQualityMetrics& candidate,
    const SuggestionQualityThresholds& thresholds) {
    if (candidate.relevant_samples == 0 || candidate.empty_samples == 0) {
        return {false, "quality_gate_dataset_incomplete"};
    }
    if (candidate.recall_at_5 < thresholds.minimum_recall_at_5) {
        return {false, "quality_gate_recall_below_minimum"};
    }
    if (candidate.mean_reciprocal_rank < thresholds.minimum_mrr) {
        return {false, "quality_gate_mrr_below_minimum"};
    }
    if (candidate.recall_at_5 + 1e-9 <
        baseline.recall_at_5 + thresholds.minimum_recall_improvement) {
        return {false, "quality_gate_recall_regression"};
    }
    if (candidate.mean_reciprocal_rank + 1e-9 <
        baseline.mean_reciprocal_rank + thresholds.minimum_mrr_improvement) {
        return {false, "quality_gate_mrr_regression"};
    }
    if (candidate.false_trigger_rate >
        thresholds.maximum_false_trigger_rate + 1e-9) {
        return {false, "quality_gate_false_trigger_rate"};
    }
    return {true, "quality_gate_passed"};
}

}  // namespace ohmymeme
