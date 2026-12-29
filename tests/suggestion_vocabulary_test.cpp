#include "ohmymeme/database.h"
#include "ohmymeme/default_suggestion_dictionary.h"
#include "ohmymeme/suggestion_vocabulary.h"

#include <filesystem>
#include <iostream>

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-suggestion-vocabulary-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    ohmymeme::Database database(root / "memes.db");
    const auto tables = database.table_names();
    for (const auto* name : {"suggestion_keywords", "suggestion_phrase_stats",
                             "suggestion_feedback", "suggestion_index_meta",
                             "suggestion_overrides",
                             "suggestion_semantic_documents"}) {
    if (!tables.contains(name)) {
            std::cerr << "missing suggestion learning table: " << name << '\n';
            return 1;
        }
    }

    const auto default_dictionary =
        ohmymeme::build_default_suggestion_dictionary();
    if (default_dictionary.version.empty() ||
        default_dictionary.intent_count < 60 ||
        default_dictionary.standard_phrase_count < 3000 ||
        default_dictionary.alias_count < 10000) {
        std::cerr << "default dictionary coverage is below the v2 contract\n";
        return 2;
    }
    const auto has_phrase = [&](const std::wstring& phrase) {
        return std::any_of(default_dictionary.entries.begin(),
                           default_dictionary.entries.end(),
                           [&](const auto& entry) {
                               return entry.keyword == phrase;
                           });
    };
    for (const auto& phrase : {L"笑不活了", L"绷不住了", L"破防了",
                               L"达咩", L"我真的会谢", L"阴阳怪气",
                               L"催一下", L"辛苦啦"}) {
        if (!has_phrase(phrase)) {
            std::cerr << "default dictionary missed required network phrase\n";
            return 3;
        }
    }
    ohmymeme::SuggestionVocabulary default_vocabulary;
    default_vocabulary.replace(
        {{L"阴阳怪气", L"sarcasm", 0, 1.0F},
         {L"我真的会谢", L"silence", 0, 1.0F}});
    const auto default_match =
        default_vocabulary.match_suffix(L"你这话真是阴阳怪气");
    if (!default_match || default_match->query != L"阴阳怪气" ||
        default_match->intent != L"sarcasm" || default_match->meme_id != 0) {
        std::cerr << "intent-only default vocabulary entry was rejected\n";
        return 4;
    }

    const auto laugh = database.add_meme("laugh.png", "hash-laugh");
    const auto thanks = database.add_meme("thanks.png", "hash-thanks");
    database.replace_suggestion_keywords(
        "fixture-model",
        {{laugh, "笑死", "笑死", "laugh", "semantic", 0.92,
          "fixture-model"},
         {laugh, "哈哈", "哈哈", "laugh", "synonym", 0.84,
          "fixture-model"},
         {thanks, "谢谢", "谢谢", "thanks", "ocr", 0.97,
          "fixture-model"}});
    const auto stored = database.suggestion_keywords();
    const auto laugh_candidates =
        database.suggestion_keywords_for_phrase("笑死");
    if (stored.size() != 3 || laugh_candidates.size() != 1 ||
        laugh_candidates.front().meme_id != laugh ||
        laugh_candidates.front().source != "semantic") {
        std::cerr << "suggestion keyword persistence failed\n";
        return 5;
    }

    database.record_suggestion_trigger("笑不活了");
    database.record_suggestion_success("笑不活了", "笑不活了", "laugh",
                                       laugh, "hash-laugh", "fixture-model",
                                       "qq");
    if (database.suggestion_success_count("笑不活了", laugh) != 1 ||
        database.suggestion_keywords_for_phrase("笑不活了").size() != 1) {
        std::cerr << "successful click did not create learned keyword\n";
        return 6;
    }
    database.set_suggestion_index_meta("state", "ready");
    if (database.suggestion_index_meta("state") != "ready") {
        std::cerr << "suggestion index metadata failed\n";
        return 7;
    }

    database.set_suggestion_override(
        laugh, false, {"笑死", "绷不住了"}, {"严肃场合"}, {"看见离谱内容"});
    const auto overrides = database.suggestion_overrides();
    if (overrides.size() != 1 || overrides.front().meme_id != laugh ||
        overrides.front().disabled ||
        overrides.front().trigger_phrases !=
            std::vector<std::string>{"笑死", "绷不住了"} ||
        overrides.front().excluded_phrases !=
            std::vector<std::string>{"严肃场合"} ||
        overrides.front().contexts !=
            std::vector<std::string>{"看见离谱内容"}) {
        std::cerr << "suggestion override persistence failed\n";
        return 8;
    }

    database.upsert_suggestion_semantic_document(
        {laugh, "hash-laugh", "pipeline-v2", "ocr+vision+semantic-v1",
         {{"ocr_text", "哈哈"},
          {"emotion", "开心"},
          {"contexts", {"看到好笑内容", "自嘲"}}},
         0.93, ""});
    const auto semantic_document =
        database.suggestion_semantic_document(laugh);
    if (!semantic_document ||
        semantic_document->pipeline_version != "pipeline-v2" ||
        semantic_document->model_contract != "ocr+vision+semantic-v1" ||
        semantic_document->document.value("ocr_text", std::string()) !=
            "哈哈" ||
        semantic_document->confidence != 0.93) {
        std::cerr << "semantic document persistence failed\n";
        return 9;
    }

    ohmymeme::SuggestionVocabulary vocabulary;
    vocabulary.replace({
        {L"哈哈", L"laugh", 2, 0.8F},
        {L"笑死", L"laugh", 1, 0.9F},
        {L"谢谢", L"thanks", 3, 0.95F},
    });

    const auto match = vocabulary.match_suffix(L"我真的笑死");
    if (!match || match->query != L"笑死" || match->intent != L"laugh" ||
        match->meme_id != 1 || match->start != 3 || match->end != 5) {
        std::cerr << "dynamic vocabulary suffix matching failed\n";
        return 10;
    }

    vocabulary.add_learned_keyword(L"笑不活了", L"laugh", 1);
    const auto learned = vocabulary.match_suffix(L"这也太笑不活了");
    if (!learned || learned->meme_id != 1 || learned->query != L"笑不活了") {
        std::cerr << "learned keyword matching failed\n";
        return 11;
    }

    if (vocabulary.match_suffix(L"普通长句").has_value()) {
        std::cerr << "unrelated text matched dynamic vocabulary\n";
        return 12;
    }

    database.delete_meme(laugh);
    if (!database.suggestion_overrides().empty() ||
        database.suggestion_semantic_document(laugh).has_value()) {
        std::cerr << "suggestion metadata delete cascade failed\n";
        return 13;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
