#include "ohmymeme/recommendation_service.h"

#include "ohmymeme/database.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ohmymeme {
namespace {

constexpr std::size_t kMaximumRecommendations = 18;
constexpr char kTagSeparator = '\x1f';
constexpr float kDefaultMinimumSemanticScore = 0.25F;
constexpr float kDefaultMaximumSemanticScoreGap = 0.08F;
constexpr float kIntentMinimumSemanticScore = 0.40F;
constexpr float kIntentMaximumSemanticScoreGap = 0.01F;
constexpr float kThanksMaximumSemanticScoreGap = 0.0045F;
constexpr float kConfirmationMaximumSemanticScoreGap = 0.003F;

std::string normalize(std::string value) {
    const auto first = std::find_if_not(value.begin(), value.end(), [](char ch) {
        return std::isspace(static_cast<unsigned char>(ch)) != 0;
    });
    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](char ch) {
                          return std::isspace(static_cast<unsigned char>(ch)) != 0;
                      }).base();
    if (first >= last) {
        return {};
    }
    value = std::string(first, last);
    std::transform(value.begin(), value.end(), value.begin(), [](char ch) {
        const auto byte = static_cast<unsigned char>(ch);
        return byte < 0x80 ? static_cast<char>(std::tolower(byte)) : ch;
    });
    return value;
}

std::string filename_stem(std::string value) {
    const auto slash = value.find_last_of("/\\");
    if (slash != std::string::npos) {
        value.erase(0, slash + 1);
    }
    const auto dot = value.find_last_of('.');
    if (dot != std::string::npos) {
        value.erase(dot);
    }
    return value;
}

std::vector<std::string> split_tags(const std::string& value) {
    std::vector<std::string> tags;
    std::size_t start = 0;
    while (start <= value.size()) {
        const auto end = value.find(kTagSeparator, start);
        auto tag = value.substr(start, end - start);
        if (!tag.empty()) {
            tags.push_back(std::move(tag));
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return tags;
}

std::string semantic_query_for(const std::string& query) {
    if (query == "谢谢" || query == "多谢" || query == "感谢" ||
        query == "谢了") {
        return "表达感谢 鞠躬 双手合十 说谢谢的表情包";
    }
    if (query == "抱抱" || query == "抱一下" || query == "摸摸") {
        return "两个人拥抱 抱抱 贴贴的表情包";
    }
    if (query == "别哭了" || query == "别难过" || query == "没事的" ||
        query == "不哭") {
        return "表达安慰 别哭 不难过 没事的表情包";
    }
    if (query == "关心" || query == "担心你" || query == "注意身体") {
        return "表达安慰 别哭 不难过 没事的表情包";
    }
    if (query == "开心" || query == "高兴") {
        return "表达开心 高兴 喜悦 笑的表情包";
    }
    if (query == "难过" || query == "伤心" || query == "想哭") {
        return "表达难过 伤心 想哭的表情包";
    }
    if (query == "收到" || query == "明白" || query == "好的" ||
        query == "可以") {
        return "回复对方好的 收到 明白了 确认的表情包";
    }
    if (query == "你好" || query == "早安") {
        return "表达问候 你好 早安的表情包";
    }
    if (query == "晚安" || query == "再见") {
        return "表达晚安 再见 告别的表情包";
    }
    if (query == "疑问" || query == "真的吗") {
        return "满脸问号 困惑 不明白的表情包";
    }
    if (query == "惊讶") {
        return "表达惊讶 吃惊 强调的表情包";
    }
    if (query == "无语") {
        return "表达无语 沉默 无奈的表情包";
    }
    if (query == "震惊疑问") {
        return "表达震惊 惊讶 疑问的表情包";
    }
    if (query == "生气") {
        return "表达生气 愤怒 不满的表情包";
    }
    if (query == "赞同" || query == "同意") {
        return "表达赞同 同意 支持的表情包";
    }
    return query;
}

bool known_intent_query(const std::string& query) {
    return semantic_query_for(query) != query;
}

std::pair<float, float> semantic_policy_for(const std::string& query) {
    if (query == "收到" || query == "明白" || query == "好的" ||
        query == "可以") {
        return {kIntentMinimumSemanticScore,
                kConfirmationMaximumSemanticScoreGap};
    }
    if (query == "谢谢" || query == "多谢" || query == "感谢" ||
        query == "谢了") {
        return {kIntentMinimumSemanticScore,
                kThanksMaximumSemanticScoreGap};
    }
    if (known_intent_query(query)) {
        return {kIntentMinimumSemanticScore, kIntentMaximumSemanticScoreGap};
    }
    return {kDefaultMinimumSemanticScore, kDefaultMaximumSemanticScoreGap};
}

void apply_match(const std::string& query, const std::string& value,
                 double exact_score, double query_contains_score,
                 double value_contains_score, const char* exact_reason,
                 const char* contains_reason, double& score,
                 std::string& reason) {
    const auto term = normalize(value);
    if (term.empty()) {
        return;
    }
    if (term.size() == 1 &&
        static_cast<unsigned char>(term.front()) < 0x80) {
        return;
    }
    double candidate_score = 0.0;
    const char* candidate_reason = contains_reason;
    if (query == term) {
        candidate_score = exact_score;
        candidate_reason = exact_reason;
    } else if (query.find(term) != std::string::npos) {
        candidate_score = query_contains_score;
    } else if (term.find(query) != std::string::npos) {
        candidate_score = value_contains_score;
    }
    if (candidate_score > score) {
        score = candidate_score;
        reason = candidate_reason;
    }
}

}  // namespace

RecommendationService::RecommendationService(const Database& database)
    : database_(database) {}

RecommendationService::RecommendationService(
    const Database& database,
    SemanticRecommendationProvider semantic_provider)
    : database_(database), semantic_provider_(std::move(semantic_provider)) {}

std::vector<Recommendation> RecommendationService::recommend(
    const std::string& text, std::size_t limit) const {
    const auto query = normalize(text);
    limit = std::min(limit, kMaximumRecommendations);
    if (query.empty() || limit == 0) {
        return {};
    }

    std::set<long long> disabled_meme_ids;
    std::set<long long> excluded_meme_ids;
    std::set<long long> manual_meme_ids;
    for (const auto& override : database_.suggestion_overrides()) {
        if (override.disabled) {
            disabled_meme_ids.insert(override.meme_id);
            continue;
        }
        if (std::any_of(override.excluded_phrases.begin(),
                        override.excluded_phrases.end(),
                        [&query](const auto& phrase) {
                            return normalize(phrase) == query;
                        })) {
            excluded_meme_ids.insert(override.meme_id);
            continue;
        }
        if (std::any_of(override.trigger_phrases.begin(),
                        override.trigger_phrases.end(),
                        [&query](const auto& phrase) {
                            return normalize(phrase) == query;
                        })) {
            manual_meme_ids.insert(override.meme_id);
        }
        if (std::any_of(override.contexts.begin(), override.contexts.end(),
                        [&query](const auto& context) {
                            return normalize(context) == query;
                        })) {
            manual_meme_ids.insert(override.meme_id);
        }
    }

    const auto keyword_records =
        database_.suggestion_keywords_for_phrase(query);
    const bool dynamic_index_ready =
        database_.suggestion_index_meta("state") == "ready";
    std::set<long long> keyword_meme_ids;
    std::map<long long, double> keyword_scores;
    for (const auto& record : keyword_records) {
        keyword_meme_ids.insert(record.meme_id);
        keyword_scores[record.meme_id] =
            (std::max)(keyword_scores[record.meme_id], record.confidence);
    }

    const auto rows = database_.recommendation_candidates(
        dynamic_index_ready || semantic_provider_ ? std::string() : query);
    const auto rank = [&](const std::map<long long, float>& semantic_scores) {
        float highest_semantic_score = 0.0F;
        for (const auto& [meme_id, score] : semantic_scores) {
            static_cast<void>(meme_id);
            highest_semantic_score =
                (std::max)(highest_semantic_score, score);
        }
        const auto [minimum_semantic_score, maximum_semantic_score_gap] =
            semantic_policy_for(query);
        std::vector<std::pair<Recommendation, std::string>> ranked;
        for (const auto& row : rows) {
            Recommendation recommendation;
            recommendation.meme_id = row.at("id").get<long long>();
            if (disabled_meme_ids.contains(recommendation.meme_id) ||
                excluded_meme_ids.contains(recommendation.meme_id)) {
                continue;
            }
            const bool manually_triggered =
                manual_meme_ids.contains(recommendation.meme_id);
            double lexical_score = 0.0;
            std::string lexical_reason;
            apply_match(query, row.value("original_name", std::string()),
                        100.0, 75.0, 70.0, "name_exact", "name_contains",
                        lexical_score, lexical_reason);
            apply_match(query,
                        filename_stem(row.value("filename", std::string())),
                        100.0, 75.0, 70.0, "name_exact", "name_contains",
                        lexical_score, lexical_reason);
            for (const auto& tag :
                 split_tags(row.value("suggestion_tags", std::string()))) {
                apply_match(query, tag, 75.0, 65.0, 60.0, "tag_exact",
                            "tag_contains", lexical_score, lexical_reason);
            }
            const auto semantic =
                semantic_scores.contains(recommendation.meme_id)
                    ? semantic_scores.at(recommendation.meme_id)
                    : 0.0F;
            const bool semantic_confident =
                semantic >= minimum_semantic_score &&
                semantic >=
                    highest_semantic_score - maximum_semantic_score_gap;
            const bool keyword_confident =
                keyword_scores.contains(recommendation.meme_id) &&
                keyword_scores.at(recommendation.meme_id) >= 0.30;
            if (lexical_score == 0.0 && !semantic_confident &&
                !keyword_confident && !manually_triggered) {
                continue;
            }
            if (manually_triggered) {
                recommendation.score = 2.0;
                recommendation.reason = "manual";
                ranked.emplace_back(std::move(recommendation),
                                    row.value("file_hash", std::string()));
                continue;
            }
            const auto accepted_semantic =
                semantic_confident ? semantic : 0.0F;
            recommendation.score =
                (lexical_score / 100.0) * 0.35 +
                static_cast<double>(accepted_semantic) * 0.50;
            recommendation.reason =
                accepted_semantic > 0.0F && lexical_score == 0.0
                    ? "semantic"
                    : lexical_reason;
            if (const auto keyword =
                    keyword_scores.find(recommendation.meme_id);
                keyword != keyword_scores.end()) {
                recommendation.score += keyword->second * 0.35;
                recommendation.reason = "keyword_exact";
                const auto successes = database_.suggestion_success_count(
                    query, recommendation.meme_id);
                recommendation.score +=
                    (std::min)(0.20, static_cast<double>(successes) * 0.04);
            }
            if (row.value("suggestion_favorite", 0) != 0) {
                recommendation.score += 0.075;
            }
            if (!row.value("suggestion_recent_at", std::string()).empty()) {
                recommendation.score += 0.075;
            }
            ranked.emplace_back(std::move(recommendation),
                                row.value("file_hash", std::string()));
        }

        std::sort(ranked.begin(), ranked.end(), [](const auto& left,
                                                    const auto& right) {
            if (left.first.score != right.first.score) {
                return left.first.score > right.first.score;
            }
            return left.first.meme_id < right.first.meme_id;
        });
        std::set<std::string> hashes;
        std::vector<Recommendation> result;
        for (auto& [recommendation, hash] : ranked) {
            if (!hash.empty() && !hashes.insert(hash).second) continue;
            result.push_back(std::move(recommendation));
            if (result.size() == limit) break;
        }
        return result;
    };

    if (!semantic_provider_) {
        return rank({});
    }

    std::map<long long, float> semantic_scores;
    try {
        for (const auto& match :
             semantic_provider_(semantic_query_for(query), limit)) {
            semantic_scores[match.meme_id] =
                (std::max)(semantic_scores[match.meme_id], match.score);
        }
    } catch (...) {
        return rank({});
    }
    return rank(semantic_scores);
}

}  // namespace ohmymeme
