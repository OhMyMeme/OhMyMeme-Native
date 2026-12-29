#include "ohmymeme/suggestion_quality_gate.h"

#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    using ohmymeme::SuggestionQualitySample;

    const std::vector<SuggestionQualitySample> samples = {
        {L"谢谢", {7}, false},
        {L"别哭", {9, 10}, false},
        {L"今天下午三点开会", {}, true},
    };
    const auto baseline = ohmymeme::evaluate_suggestion_quality(
        samples, [](const std::wstring& phrase) {
            if (phrase == L"谢谢") {
                return std::vector<long long>{7};
            }
            if (phrase == L"别哭") {
                return std::vector<long long>{4, 9};
            }
            return std::vector<long long>{5};
        });
    const auto candidate = ohmymeme::evaluate_suggestion_quality(
        samples, [](const std::wstring& phrase) {
            if (phrase == L"谢谢") {
                return std::vector<long long>{7};
            }
            if (phrase == L"别哭") {
                return std::vector<long long>{9};
            }
            return std::vector<long long>{};
        });
    if (baseline.recall_at_5 != 1.0 || baseline.mean_reciprocal_rank != 0.75 ||
        baseline.false_trigger_rate != 1.0 || candidate.recall_at_5 != 1.0 ||
        candidate.mean_reciprocal_rank != 1.0 ||
        candidate.false_trigger_rate != 0.0) {
        std::cerr << "quality metrics mismatch\n";
        return 1;
    }

    ohmymeme::SuggestionQualityThresholds thresholds;
    thresholds.minimum_recall_at_5 = 0.8;
    thresholds.minimum_mrr = 0.7;
    thresholds.maximum_false_trigger_rate = 0.1;
    thresholds.minimum_recall_improvement = 0.0;
    thresholds.minimum_mrr_improvement = 0.1;
    const auto accepted = ohmymeme::decide_suggestion_quality(
        baseline, candidate, thresholds);
    if (!accepted.accepted || accepted.reason != "quality_gate_passed") {
        std::cerr << "improved candidate was rejected\n";
        return 2;
    }

    const auto rejected = ohmymeme::decide_suggestion_quality(
        candidate, baseline, thresholds);
    if (rejected.accepted || rejected.reason != "quality_gate_mrr_regression") {
        std::cerr << "regressed candidate was accepted\n";
        return 3;
    }

    const auto root = std::filesystem::temp_directory_path() /
                      L"ohmymeme-native-quality-gate-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto dataset_path = root / L"quality.json";
    {
        std::ofstream output(dataset_path, std::ios::binary);
        output << R"({"version":"authorized-v1","samples":[)"
                  R"({"phrase":"thanks","expected_meme_ids":[7]},)"
                  R"({"phrase":"ordinary sentence","expect_empty":true})"
                  R"(]})";
    }
    const auto dataset = ohmymeme::load_suggestion_quality_dataset(dataset_path);
    if (dataset.version != "authorized-v1" || dataset.samples.size() != 2 ||
        !dataset.samples[1].expect_empty) {
        std::cerr << "quality dataset load failed\n";
        return 4;
    }
    const auto invalid_path = root / L"invalid.json";
    {
        std::ofstream output(invalid_path, std::ios::binary);
        output << R"({"version":"invalid","samples":[)"
                  R"({"phrase":"missing labels"})"
                  R"(]})";
    }
    try {
        static_cast<void>(
            ohmymeme::load_suggestion_quality_dataset(invalid_path));
        std::cerr << "invalid quality dataset was accepted\n";
        return 5;
    } catch (const std::runtime_error& exception) {
        if (std::string(exception.what()) !=
            "quality_dataset_invalid_sample") {
            return 6;
        }
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
