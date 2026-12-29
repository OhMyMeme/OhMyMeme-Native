#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ohmymeme {

struct DefaultDictionaryEntry {
    std::wstring keyword;
    std::wstring intent;
    bool alias = false;
};

struct DefaultSuggestionDictionary {
    std::string version;
    std::size_t intent_count = 0;
    std::size_t standard_phrase_count = 0;
    std::size_t alias_count = 0;
    std::vector<DefaultDictionaryEntry> entries;
};

// Builds the versioned, bundled Chinese network-chat suggestion dictionary.
[[nodiscard]] DefaultSuggestionDictionary
build_default_suggestion_dictionary();

}  // namespace ohmymeme
