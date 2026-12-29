#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

class Database;

struct Recommendation {
    long long meme_id = 0;
    double score = 0.0;
    std::string reason;
};

struct SemanticRecommendation {
    long long meme_id = 0;
    float score = 0.0F;
};

using SemanticRecommendationProvider = std::function<
    std::vector<SemanticRecommendation>(const std::string&, std::size_t)>;

class RecommendationService {
public:
    explicit RecommendationService(const Database& database);
    RecommendationService(const Database& database,
                          SemanticRecommendationProvider semantic_provider);

    // Returns ranked local candidates without persisting the input text.
    [[nodiscard]] std::vector<Recommendation> recommend(
        const std::string& text, std::size_t limit = 18) const;

private:
    const Database& database_;
    SemanticRecommendationProvider semantic_provider_;
};

}  // namespace ohmymeme
