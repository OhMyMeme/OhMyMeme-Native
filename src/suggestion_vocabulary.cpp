#include "ohmymeme/suggestion_vocabulary.h"

#include <algorithm>

namespace ohmymeme {
namespace {

bool ends_with(const std::wstring& text, const std::wstring& suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) ==
               0;
}

}  // namespace

void SuggestionVocabulary::replace(std::vector<VocabularyEntry> entries) {
    entries.erase(
        std::remove_if(entries.begin(), entries.end(), [](const auto& entry) {
            return entry.keyword.empty() || entry.intent.empty() ||
                   entry.meme_id < 0;
        }),
        entries.end());
    std::sort(entries.begin(), entries.end(), [](const auto& left,
                                                 const auto& right) {
        if (left.keyword.size() != right.keyword.size()) {
            return left.keyword.size() > right.keyword.size();
        }
        if (left.confidence != right.confidence) {
            return left.confidence > right.confidence;
        }
        return left.meme_id < right.meme_id;
    });
    entries_ = std::move(entries);
}

void SuggestionVocabulary::add_learned_keyword(const std::wstring& keyword,
                                               const std::wstring& intent,
                                               long long meme_id,
                                               float confidence) {
    if (keyword.empty() || meme_id <= 0) {
        return;
    }
    entries_.push_back({keyword, intent, meme_id, confidence});
    replace(std::move(entries_));
}

std::optional<VocabularyMatch> SuggestionVocabulary::match_suffix(
    const std::wstring& text) const {
    for (const auto& entry : entries_) {
        if (!ends_with(text, entry.keyword)) {
            continue;
        }
        return VocabularyMatch{text.size() - entry.keyword.size(),
                               text.size(), entry.keyword, entry.intent,
                               entry.meme_id};
    }
    return std::nullopt;
}

std::vector<VocabularyEntry> SuggestionVocabulary::entries() const {
    return entries_;
}

}  // namespace ohmymeme
