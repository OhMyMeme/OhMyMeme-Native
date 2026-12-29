#include "ohmymeme/text_observer.h"

#include "ohmymeme/diagnostic_log.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace ohmymeme {
namespace {

struct IntentPhrase {
    std::wstring_view phrase;
    std::wstring_view intent;
};

constexpr std::array kIntentPhrases{
    IntentPhrase{L"注意身体", L"care"},
    IntentPhrase{L"担心你", L"care"},
    IntentPhrase{L"别难过", L"comfort"},
    IntentPhrase{L"没事的", L"comfort"},
    IntentPhrase{L"抱一下", L"hug"},
    IntentPhrase{L"太好了", L"happy"},
    IntentPhrase{L"别哭了", L"comfort"},
    IntentPhrase{L"真的吗", L"question"},
    IntentPhrase{L"谢谢", L"thanks"},
    IntentPhrase{L"多谢", L"thanks"},
    IntentPhrase{L"感谢", L"thanks"},
    IntentPhrase{L"谢了", L"thanks"},
    IntentPhrase{L"抱抱", L"hug"},
    IntentPhrase{L"摸摸", L"hug"},
    IntentPhrase{L"不哭", L"comfort"},
    IntentPhrase{L"关心", L"care"},
    IntentPhrase{L"开心", L"happy"},
    IntentPhrase{L"高兴", L"happy"},
    IntentPhrase{L"难过", L"sad"},
    IntentPhrase{L"伤心", L"sad"},
    IntentPhrase{L"想哭", L"sad"},
    IntentPhrase{L"收到", L"confirmation"},
    IntentPhrase{L"明白", L"confirmation"},
    IntentPhrase{L"好的", L"confirmation"},
    IntentPhrase{L"可以", L"confirmation"},
    IntentPhrase{L"早安", L"greeting"},
    IntentPhrase{L"晚安", L"goodbye"},
    IntentPhrase{L"你好", L"greeting"},
    IntentPhrase{L"再见", L"goodbye"},
    IntentPhrase{L"生气", L"angry"},
    IntentPhrase{L"赞同", L"agreement"},
    IntentPhrase{L"同意", L"agreement"},
};

struct TriggerMatch {
    std::size_t start = 0;
    std::size_t end = 0;
    std::wstring query;
    std::wstring intent;
};

bool ends_with(const std::wstring& text, std::wstring_view suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) ==
               0;
}

void trim_uia_line_breaks(std::wstring& text) {
    while (!text.empty() &&
           (text.back() == L'\r' || text.back() == L'\n')) {
        text.pop_back();
    }
}

std::optional<TriggerMatch> punctuation_match(const std::wstring& text) {
    if (text.empty()) return std::nullopt;
    const auto end = text.size();
    if (text.back() == L'…') {
        std::size_t start = end - 1;
        while (start > 0 && text[start - 1] == L'…') --start;
        return TriggerMatch{start, end, L"无语", L"silence"};
    }
    if (text.back() == L'.') {
        std::size_t start = end - 1;
        while (start > 0 && text[start - 1] == L'.') --start;
        if (end - start >= 3) {
            return TriggerMatch{start, end, L"无语", L"silence"};
        }
        return std::nullopt;
    }
    const auto question = [](wchar_t value) {
        return value == L'?' || value == L'？';
    };
    const auto exclamation = [](wchar_t value) {
        return value == L'!' || value == L'！';
    };
    if (!question(text.back()) && !exclamation(text.back())) {
        return std::nullopt;
    }
    std::size_t start = end - 1;
    bool has_question = question(text.back());
    bool has_exclamation = exclamation(text.back());
    while (start > 0 &&
           (question(text[start - 1]) || exclamation(text[start - 1]))) {
        --start;
        has_question = has_question || question(text[start]);
        has_exclamation = has_exclamation || exclamation(text[start]);
    }
    if (has_question && has_exclamation) {
        return TriggerMatch{start, end, L"震惊疑问", L"surprised_question"};
    }
    if (has_question) {
        return TriggerMatch{start, end, L"疑问", L"question"};
    }
    return TriggerMatch{start, end, L"惊讶", L"surprise"};
}

std::optional<TriggerMatch> phrase_match(
    const std::wstring& text,
    const std::vector<VocabularyEntry>& dynamic_entries,
    SuggestionTriggerStrategy strategy) {
    const float confidence_threshold =
        strategy == SuggestionTriggerStrategy::conservative
            ? 0.85F
            : strategy == SuggestionTriggerStrategy::aggressive ? 0.50F : 0.70F;
    if (!dynamic_entries.empty()) {
        const auto* best = static_cast<const VocabularyEntry*>(nullptr);
        for (const auto& entry : dynamic_entries) {
            if (entry.confidence >= confidence_threshold &&
                entry.keyword.size() <= text.size() &&
                text.compare(text.size() - entry.keyword.size(),
                             entry.keyword.size(), entry.keyword) == 0 &&
                (best == nullptr || entry.keyword.size() > best->keyword.size() ||
                 (entry.keyword.size() == best->keyword.size() &&
                  entry.confidence > best->confidence))) {
                best = &entry;
            }
        }
        if (best != nullptr) {
            return TriggerMatch{text.size() - best->keyword.size(), text.size(),
                                best->keyword, best->intent};
        }
    }
    const IntentPhrase* best = nullptr;
    for (const auto& entry : kIntentPhrases) {
        if (ends_with(text, entry.phrase) &&
            (best == nullptr || entry.phrase.size() > best->phrase.size())) {
            best = &entry;
        }
    }
    if (best == nullptr) return std::nullopt;
    return TriggerMatch{text.size() - best->phrase.size(), text.size(),
                        std::wstring(best->phrase),
                        std::wstring(best->intent)};
}

std::optional<TriggerMatch> completed_trigger(
    const std::wstring& text,
    const std::vector<VocabularyEntry>& dynamic_entries,
    SuggestionTriggerStrategy strategy) {
    if (const auto punctuation = punctuation_match(text)) {
        return punctuation;
    }
    return phrase_match(text, dynamic_entries, strategy);
}

bool same_input_surface(const InputTarget& target, InputClientKind kind,
                        std::uint32_t process_id, std::uintptr_t window,
                        const InputRect& rect) {
    if (target.kind != kind || target.process_id != process_id ||
        target.window != window) {
        return false;
    }
    const auto overlap = [](long a1, long a2, long b1, long b2) {
        return (std::min)(a2, b2) > (std::max)(a1, b1);
    };
    return overlap(target.edit_rect.left, target.edit_rect.right, rect.left,
                   rect.right) &&
           overlap(target.edit_rect.top, target.edit_rect.bottom, rect.top,
                   rect.bottom);
}

bool looks_like_ime_replacement(const std::wstring& previous,
                                const std::wstring& current) {
    const auto has_ascii_word = [](const std::wstring& value) {
        return std::any_of(value.begin(), value.end(), [](wchar_t character) {
            return (character >= L'a' && character <= L'z') ||
                   (character >= L'A' && character <= L'Z');
        });
    };
    const auto has_non_ascii = [](const std::wstring& value) {
        return std::any_of(value.begin(), value.end(), [](wchar_t character) {
            return character > 0x7f;
        });
    };
    return (has_ascii_word(previous) && has_non_ascii(current)) ||
           (has_non_ascii(previous) && has_ascii_word(current));
}

}  // namespace

TextObserver::TextObserver(RecommendCallback recommend, HideCallback hide,
                           std::chrono::milliseconds debounce)
    : TextObserver(std::move(recommend), std::move(hide), debounce,
                   VocabularySnapshotProvider{}) {}

TextObserver::TextObserver(RecommendCallback recommend, HideCallback hide,
                           std::chrono::milliseconds debounce,
                           VocabularyProvider vocabulary_provider,
                           SuggestionTriggerStrategy strategy)
    : recommend_(std::move(recommend)),
      hide_(std::move(hide)),
      debounce_(debounce),
      strategy_(strategy),
      vocabulary_provider_(std::move(vocabulary_provider)) {}

TextObserver::TextObserver(
    RecommendCallback recommend, HideCallback hide,
    std::chrono::milliseconds debounce,
    VocabularySnapshotProvider vocabulary_snapshot_provider,
    SuggestionTriggerStrategy strategy)
    : recommend_(std::move(recommend)),
      hide_(std::move(hide)),
      vocabulary_snapshot_provider_(std::move(vocabulary_snapshot_provider)),
      debounce_(debounce),
      strategy_(strategy) {}

bool TextObserver::eligible(const InputTarget& target) const {
    return input_target_ready(target);
}

void TextObserver::hide_visible() {
    if (visible_ && hide_) hide_();
    visible_ = false;
}

void TextObserver::reset_target(const InputTarget& target) {
    pending_.reset();
    pending_trigger_.reset();
    due_.reset();
    triggered_.clear();
    last_target_key_ = target.element_key;
    last_target_kind_ = target.kind;
    last_process_id_ = target.process_id;
    last_window_ = target.window;
    last_edit_rect_ = target.edit_rect;
    last_text_ = target.text;
}

void TextObserver::update(const InputTarget& target, Clock::time_point now) {
    if (!eligible(target)) {
        clear();
        return;
    }
    InputTarget observed = target;
    trim_uia_line_breaks(observed.text);
    static const auto empty_entries =
        std::make_shared<const std::vector<VocabularyEntry>>();
    auto vocabulary = vocabulary_snapshot_provider_
                          ? vocabulary_snapshot_provider_()
                          : VocabularySnapshot{};
    if (!vocabulary && vocabulary_provider_) {
        vocabulary = std::make_shared<const std::vector<VocabularyEntry>>(
            vocabulary_provider_());
    }
    if (!vocabulary) {
        vocabulary = empty_entries;
    }
    const auto& dynamic_entries = vocabulary ? *vocabulary : *empty_entries;
    const bool same_surface =
        !last_target_key_.empty() &&
        same_input_surface(observed, last_target_kind_, last_process_id_,
                           last_window_, last_edit_rect_) &&
        looks_like_ime_replacement(last_text_, observed.text);
    if (last_target_key_.empty() ||
        (observed.element_key != last_target_key_ && !same_surface)) {
        hide_visible();
        reset_target(observed);
        return;
    }
    if (observed.element_key != last_target_key_) {
        last_target_key_ = observed.element_key;
        last_edit_rect_ = observed.edit_rect;
    }
    if (observed.text == last_text_) {
        return;
    }

    std::size_t common = 0;
    const auto shared = (std::min)(last_text_.size(), observed.text.size());
    while (common < shared && last_text_[common] == observed.text[common]) {
        ++common;
    }
    const bool append = common == last_text_.size() &&
                        observed.text.size() > last_text_.size();
    const bool deletion = common == observed.text.size() &&
                          observed.text.size() < last_text_.size();
    if (!append) {
        pending_.reset();
        pending_trigger_.reset();
        due_.reset();
        if (deletion) {
            const auto old_size = triggered_.size();
            std::erase_if(triggered_, [&](const auto& trigger) {
                return trigger.end > observed.text.size();
            });
            if (triggered_.size() != old_size) hide_visible();
        } else {
            triggered_.clear();
            hide_visible();
        }
        const auto previous_text_size = last_text_.size();
        last_text_ = observed.text;
        const auto changed_suffix_old = previous_text_size < common
                                           ? 0
                                           : previous_text_size - common;
        const auto changed_suffix_new = observed.text.size() < common
                                           ? 0
                                           : observed.text.size() - common;
        const auto replacement =
            completed_trigger(observed.text, dynamic_entries, strategy_);
        if (!deletion && replacement && replacement->start >= common &&
            replacement->end > common && changed_suffix_old <= 16 &&
            changed_suffix_new <= 16) {
            const auto already_triggered = std::any_of(
                triggered_.begin(), triggered_.end(), [&](const auto& trigger) {
                    return trigger.intent == replacement->intent &&
                           trigger.start == replacement->start;
                });
            if (!already_triggered) {
                pending_trigger_ = TriggerRange{
                    replacement->start, replacement->end, replacement->query,
                    replacement->intent};
                pending_ = TextSnapshot{
                    observed.element_key, replacement->query,
                    observed.edit_rect, ++revision_};
                due_ = now + debounce_;
            }
        }
        return;
    }

    const auto previous_size = last_text_.size();
    last_text_ = observed.text;
    const auto match = completed_trigger(observed.text, dynamic_entries, strategy_);
    if (!match || match->end <= previous_size) return;

    const auto already_triggered = std::any_of(
        triggered_.begin(), triggered_.end(), [&](const auto& trigger) {
            if (trigger.intent == match->intent &&
                trigger.start == match->start) {
                return true;
            }
            return match->intent == L"question" &&
                   trigger.intent == match->intent &&
                   trigger.end == match->start;
        });
    if (already_triggered) return;
    if (pending_trigger_ && pending_trigger_->intent == match->intent &&
        pending_trigger_->start == match->start) {
        pending_trigger_->end = match->end;
        return;
    }

    pending_trigger_ = TriggerRange{match->start, match->end, match->query,
                                    match->intent};
    pending_ = TextSnapshot{observed.element_key, match->query,
                            observed.edit_rect,
                            ++revision_};
    due_ = now + debounce_;
}

void TextObserver::poll(Clock::time_point now) {
    if (!pending_ || !due_ || now < *due_) return;
    const auto snapshot = *pending_;
    const auto trigger = *pending_trigger_;
    pending_.reset();
    pending_trigger_.reset();
    due_.reset();
    triggered_.push_back(trigger);
    visible_ = true;
    std::string intent_id;
    intent_id.reserve(trigger.intent.size());
    for (const auto character : trigger.intent) {
        intent_id.push_back(character < 0x80 ? static_cast<char>(character)
                                             : '?');
    }
    write_diagnostic_log("suggestion_observer",
                         "trigger intent=" + intent_id +
                             " revision=" + std::to_string(snapshot.revision));
    if (recommend_) recommend_(snapshot);
}

void TextObserver::clear() {
    pending_.reset();
    pending_trigger_.reset();
    due_.reset();
    last_target_key_.clear();
    last_target_kind_ = InputClientKind::unknown;
    last_process_id_ = 0;
    last_window_ = 0;
    last_edit_rect_ = {};
    last_text_.clear();
    triggered_.clear();
    hide_visible();
}

void TextObserver::set_strategy(SuggestionTriggerStrategy strategy) {
    if (strategy_ == strategy) return;
    strategy_ = strategy;
    pending_.reset();
    pending_trigger_.reset();
    due_.reset();
}

}  // namespace ohmymeme
