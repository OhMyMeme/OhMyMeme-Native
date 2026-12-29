#include "ohmymeme/database.h"
#include "ohmymeme/recommendation_service.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

std::filesystem::path test_root() {
    return std::filesystem::temp_directory_path() /
           "ohmymeme-native-suggestion-recommendation-test";
}

std::vector<long long> ids(
    const std::vector<ohmymeme::Recommendation>& recommendations) {
    std::vector<long long> result;
    for (const auto& recommendation : recommendations) {
        result.push_back(recommendation.meme_id);
    }
    return result;
}

}  // namespace

int main() {
    const auto root = test_root();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    ohmymeme::Database database(root / "memes.db");
    const auto exact = database.add_meme(
        "exact.png", "hash-exact", 1, 1, 1, "image/png", "好笑", {});
    const auto tag = database.add_meme(
        "tag.png", "hash-tag", 1, 1, 1, "image/png", "反应图", {"好笑"});
    const auto recent = database.add_meme(
        "recent.png", "hash-recent", 1, 1, 1, "image/png", "真的好笑", {});
    database.record_use(recent);
    if (!database.toggle_favorite(tag)) {
        std::cerr << "favorite setup failed\n";
        return 1;
    }

    ohmymeme::RecommendationService service(database);
    const auto ranked = service.recommend("好笑");
    if (ranked.size() != 3 || ranked.at(0).meme_id != exact ||
        ranked.at(0).reason != "name_exact" ||
        ranked.at(1).meme_id != tag || ranked.at(1).reason != "tag_exact" ||
        ranked.at(2).meme_id != recent ||
        !(ranked.at(0).score > ranked.at(1).score &&
          ranked.at(1).score > ranked.at(2).score)) {
        std::cerr << "name, tag, or lightweight recent ranking failed\n";
        return 1;
    }

    const auto stable_first = database.add_meme(
        "stable-a.png", "hash-stable-a", 1, 1, 1, "image/png", "A", {"稳定"});
    const auto stable_second = database.add_meme(
        "stable-b.png", "hash-stable-b", 1, 1, 1, "image/png", "B", {"稳定"});
    const auto stable = service.recommend("稳定");
    if (ids(stable) != std::vector<long long>{stable_first, stable_second}) {
        std::cerr << "stable tie ordering failed\n";
        return 2;
    }

    const auto duplicate_first = database.add_meme(
        "duplicate-a.png", "same-content", 1, 1, 1, "image/png", "重复", {});
    database.add_meme("duplicate-b.png", "same-content", 1, 1, 1,
                      "image/png", "重复", {});
    const auto hidden = database.add_meme(
        "hidden.gif", "hidden-carrier", 1, 1, 1, "image/gif", "重复", {},
        std::optional<std::string>("restored-hash"));
    const auto embedding_sources = database.embedding_sources();
    if (std::find_if(embedding_sources.begin(), embedding_sources.end(),
                     [hidden](const auto& row) {
                         return row.at("id").get<long long>() == hidden;
                     }) != embedding_sources.end()) {
        std::cerr << "stego carrier leaked into embedding sources\n";
        return 3;
    }
    const auto deduplicated = service.recommend("重复");
    if (deduplicated.size() != 1 ||
        deduplicated.at(0).meme_id != duplicate_first ||
        deduplicated.at(0).meme_id == hidden) {
        std::cerr << "content deduplication or stego filtering failed\n";
        return 3;
    }

    std::set<long long> limit_ids;
    for (int index = 0; index < 20; ++index) {
        limit_ids.insert(database.add_meme(
            "limit-" + std::to_string(index) + ".png",
            "hash-limit-" + std::to_string(index), 1, 1, 1, "image/png",
            "limit", {"上限"}));
    }
    const auto limited = service.recommend("上限", 20);
    if (limited.size() != 18) {
        std::cerr << "eighteen item limit failed\n";
        return 4;
    }
    for (const auto& recommendation : limited) {
        if (!limit_ids.contains(recommendation.meme_id)) {
            std::cerr << "limit result included an unrelated meme\n";
            return 5;
        }
    }

    if (!service.recommend("完全不存在的描述").empty() ||
        !service.recommend("   ").empty() ||
        !service.recommend("好笑", 0).empty()) {
        std::cerr << "empty recommendation handling failed\n";
        return 6;
    }

    const auto semantic = database.add_meme(
        "semantic.png", "hash-semantic", 1, 1, 1, "image/png", "无关键词", {});
    ohmymeme::RecommendationService hybrid(
        database, [semantic](const std::string& text, std::size_t) {
            return text == "想笑"
                       ? std::vector<ohmymeme::SemanticRecommendation>{
                             {semantic, 0.9F}}
                       : std::vector<ohmymeme::SemanticRecommendation>{};
        });
    const auto semantic_results = hybrid.recommend("想笑");
    if (semantic_results.size() != 1 ||
        semantic_results.at(0).meme_id != semantic ||
        semantic_results.at(0).reason != "semantic" ||
        semantic_results.at(0).score < 0.44 ||
        semantic_results.at(0).score > 0.46) {
        std::cerr << "semantic-only recommendation failed\n";
        return 7;
    }

    std::vector<std::string> semantic_queries;
    ohmymeme::RecommendationService intent_service(
        database,
        [&semantic_queries](const std::string& text, std::size_t) {
            semantic_queries.push_back(text);
            return std::vector<ohmymeme::SemanticRecommendation>{};
        });
    static_cast<void>(intent_service.recommend("谢谢"));
    static_cast<void>(intent_service.recommend("开心"));
    static_cast<void>(intent_service.recommend("收到"));
    static_cast<void>(intent_service.recommend("抱抱"));
    static_cast<void>(intent_service.recommend("别哭了"));
    static_cast<void>(intent_service.recommend("关心"));
    static_cast<void>(intent_service.recommend("疑问"));
    static_cast<void>(intent_service.recommend("惊讶"));
    static_cast<void>(intent_service.recommend("无语"));
    static_cast<void>(intent_service.recommend("震惊疑问"));
    static_cast<void>(intent_service.recommend("这是没有映射的长句"));
    if (semantic_queries.size() != 11 ||
        semantic_queries.at(0).find("感谢") == std::string::npos ||
        semantic_queries.at(0).find("鞠躬") == std::string::npos ||
        semantic_queries.at(0).find("双手合十") == std::string::npos ||
        semantic_queries.at(1).find("喜悦") == std::string::npos ||
        semantic_queries.at(1).find("笑") == std::string::npos ||
        semantic_queries.at(2).find("确认") == std::string::npos ||
        semantic_queries.at(2).find("收到") == std::string::npos ||
        semantic_queries.at(3).find("两个人拥抱") == std::string::npos ||
        semantic_queries.at(3).find("贴贴") == std::string::npos ||
        semantic_queries.at(4).find("安慰") == std::string::npos ||
        semantic_queries.at(5).find("别哭") == std::string::npos ||
        semantic_queries.at(6).find("满脸问号") == std::string::npos ||
        semantic_queries.at(7).find("惊讶") == std::string::npos ||
        semantic_queries.at(8).find("沉默") == std::string::npos ||
        semantic_queries.at(9).find("震惊") == std::string::npos ||
        semantic_queries.at(10) != "这是没有映射的长句") {
        std::cerr << "short intent semantic query expansion failed\n";
        return 8;
    }

    const auto strong = database.add_meme(
        "strong.png", "hash-strong", 1, 1, 1, "image/png", "强相关", {});
    const auto related = database.add_meme(
        "related.png", "hash-related", 1, 1, 1, "image/png", "相关", {});
    const auto weak = database.add_meme(
        "weak.png", "hash-weak", 1, 1, 1, "image/png", "弱相关", {});
    const auto low = database.add_meme(
        "low.png", "hash-low", 1, 1, 1, "image/png", "低相关", {});
    if (!database.toggle_favorite(weak)) {
        std::cerr << "weak favorite setup failed\n";
        return 9;
    }
    database.record_use(weak);
    ohmymeme::RecommendationService filtered(
        database, [=](const std::string&, std::size_t) {
            return std::vector<ohmymeme::SemanticRecommendation>{
                {strong, 0.62F}, {related, 0.617F}, {weak, 0.39F}, {low, 0.31F}};
        });
    if (ids(filtered.recommend("谢谢")) !=
        std::vector<long long>{strong, related}) {
        std::cerr << "semantic confidence filtering failed\n";
        return 9;
    }

    ohmymeme::RecommendationService thanks_borderline(
        database, [=](const std::string&, std::size_t) {
            return std::vector<ohmymeme::SemanticRecommendation>{
                {strong, 0.62F}, {related, 0.615F}};
        });
    if (ids(thanks_borderline.recommend("谢谢")) !=
        std::vector<long long>{strong}) {
        std::cerr << "thanks semantic window was not calibrated\n";
        return 10;
    }

    ohmymeme::RecommendationService all_weak(
        database, [weak](const std::string&, std::size_t) {
            return std::vector<ohmymeme::SemanticRecommendation>{{weak, 0.39F}};
        });
    if (!all_weak.recommend("谢谢").empty()) {
        std::cerr << "low confidence semantic results were not hidden\n";
        return 11;
    }

    ohmymeme::RecommendationService degraded(
        database, [](const std::string&, std::size_t)
                      -> std::vector<ohmymeme::SemanticRecommendation> {
            throw std::runtime_error("model unavailable");
        });
    if (ids(degraded.recommend("好笑")) != ids(service.recommend("好笑"))) {
        std::cerr << "keyword fallback after semantic failure failed\n";
        return 12;
    }

    const auto dynamic_exact = database.add_meme(
        "dynamic-exact.png", "hash-dynamic-exact", 1, 1, 1, "image/png",
        "unrelated-name", {});
    database.add_meme("dynamic-other.png", "hash-dynamic-other", 1, 1, 1,
                      "image/png", "also-unrelated", {});
    database.replace_suggestion_keywords(
        "dynamic-model",
        {{dynamic_exact, "thanks-keyword", "thanks-keyword", "thanks",
          "semantic", 0.91, "dynamic-model"}});
    database.set_suggestion_index_meta("state", "ready");
    const auto dynamic = service.recommend("thanks-keyword");
    if (dynamic.size() != 1 || dynamic.front().meme_id != dynamic_exact ||
        dynamic.front().reason != "keyword_exact") {
        std::cerr << "dynamic keyword candidate gate failed size="
                  << dynamic.size();
        if (!dynamic.empty()) {
            std::cerr << " id=" << dynamic.front().meme_id
                      << " reason=" << dynamic.front().reason;
        }
        std::cerr << '\n';
        return 13;
    }

    const auto semantic_outside_keyword = database.add_meme(
        "semantic-outside-keyword.png", "hash-semantic-outside-keyword", 1, 1,
        1, "image/png", "semantic-outside", {});
    ohmymeme::RecommendationService fused_sources(
        database, [semantic_outside_keyword](const std::string& text,
                                             std::size_t) {
            return text == "thanks-keyword"
                       ? std::vector<ohmymeme::SemanticRecommendation>{
                             {semantic_outside_keyword, 0.95F}}
                       : std::vector<ohmymeme::SemanticRecommendation>{};
        });
    const auto fused = fused_sources.recommend("thanks-keyword", 5);
    const auto fused_ids = ids(fused);
    if (fused.empty() || fused.front().meme_id != semantic_outside_keyword ||
        std::find(fused_ids.begin(), fused_ids.end(), dynamic_exact) ==
            fused_ids.end()) {
        std::cerr << "dictionary and outside-keyword semantic candidates were not fused\n";
        return 131;
    }
    if (!service.recommend("ordinary sentence without a hit").empty()) {
        std::cerr << "dynamic index incorrectly triggered on unrelated text\n";
        return 14;
    }

    const auto fallback = database.add_meme(
        "fallback.png", "hash-fallback", 1, 1, 1, "image/png",
        "fallback-only", {});
    ohmymeme::RecommendationService dynamic_semantic_fallback(
        database, [fallback](const std::string& text, std::size_t) {
            return text == "新的网络表达"
                       ? std::vector<ohmymeme::SemanticRecommendation>{
                             {fallback, 0.91F}}
                       : std::vector<ohmymeme::SemanticRecommendation>{};
        });
    const auto fallback_results =
        dynamic_semantic_fallback.recommend("新的网络表达");
    if (fallback_results.size() != 1 ||
        fallback_results.front().meme_id != fallback) {
        std::cerr << "ready dynamic index blocked semantic fallback\n";
        return 15;
    }

    database.set_suggestion_override(
        fallback, false, {"人工触发"}, {"不该触发"}, {"manual-context"});
    const auto manual = service.recommend("人工触发");
    if (manual.size() != 1 || manual.front().meme_id != fallback ||
        manual.front().reason != "manual") {
        std::cerr << "manual trigger did not take priority\n";
        return 16;
    }
    const auto manual_context = service.recommend("manual-context");
    if (manual_context.size() != 1 ||
        manual_context.front().meme_id != fallback ||
        manual_context.front().reason != "manual") {
        std::cerr << "manual context did not take priority\n";
        return 21;
    }
    if (!service.recommend("不该触发").empty()) {
        std::cerr << "manual exclusion did not suppress recommendation\n";
        return 17;
    }
    database.set_suggestion_override(fallback, true, {}, {}, {});
    if (!service.recommend("人工触发").empty()) {
        std::cerr << "disabled meme remained recommendable\n";
        return 18;
    }

    int fallback_model_calls = 0;
    ohmymeme::RecommendationService dictionary_first(
        database, [&](const std::string&, std::size_t) {
            ++fallback_model_calls;
            return std::vector<ohmymeme::SemanticRecommendation>{};
        });
    static_cast<void>(dictionary_first.recommend("好笑"));
    static_cast<void>(dictionary_first.recommend("thanks-keyword"));
    if (fallback_model_calls != 2) {
        std::cerr << "semantic candidates were not fused with dictionary hits\n";
        return 19;
    }
    static_cast<void>(dictionary_first.recommend("完整但没有词典命中的句子"));
    if (fallback_model_calls != 3) {
        std::cerr << "semantic provider did not run for triggered recommendation\n";
        return 20;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
