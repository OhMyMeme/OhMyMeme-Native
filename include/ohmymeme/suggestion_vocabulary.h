#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace ohmymeme {

struct VocabularyEntry {
    std::wstring keyword;
    std::wstring intent;
    long long meme_id = 0;
    float confidence = 0.0F;
};

struct VocabularyMatch {
    std::size_t start = 0;
    std::size_t end = 0;
    std::wstring query;
    std::wstring intent;
    long long meme_id = 0;
};

class SuggestionVocabulary {
public:
    void replace(std::vector<VocabularyEntry> entries);
    void add_learned_keyword(const std::wstring& keyword,
                             const std::wstring& intent, long long meme_id,
                             float confidence = 1.0F);
    [[nodiscard]] std::optional<VocabularyMatch> match_suffix(
        const std::wstring& text) const;
    [[nodiscard]] std::vector<VocabularyEntry> entries() const;

private:
    std::vector<VocabularyEntry> entries_;
};

}  // namespace ohmymeme
