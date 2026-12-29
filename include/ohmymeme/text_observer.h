#pragma once

#include "ohmymeme/input_context.h"
#include "ohmymeme/suggestion_vocabulary.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ohmymeme {

enum class SuggestionTriggerStrategy {
    conservative,
    balanced,
    aggressive,
};

struct TextSnapshot {
    std::string target_key;
    std::wstring text;
    InputRect edit_rect;
    std::uint64_t revision = 0;
};

class TextObserver {
public:
    using Clock = std::chrono::steady_clock;
    using RecommendCallback = std::function<void(const TextSnapshot&)>;
    using HideCallback = std::function<void()>;
    using VocabularySnapshot =
        std::shared_ptr<const std::vector<VocabularyEntry>>;
    using VocabularyProvider = std::function<std::vector<VocabularyEntry>()>;
    using VocabularySnapshotProvider = std::function<VocabularySnapshot()>;

    TextObserver(RecommendCallback recommend, HideCallback hide,
                 std::chrono::milliseconds debounce =
                     std::chrono::milliseconds(300));
    TextObserver(RecommendCallback recommend, HideCallback hide,
                 std::chrono::milliseconds debounce,
                 VocabularyProvider vocabulary_provider,
                 SuggestionTriggerStrategy strategy =
                     SuggestionTriggerStrategy::balanced);
    TextObserver(RecommendCallback recommend, HideCallback hide,
                 std::chrono::milliseconds debounce,
                 VocabularySnapshotProvider vocabulary_snapshot_provider,
                 SuggestionTriggerStrategy strategy =
                     SuggestionTriggerStrategy::balanced);
    void update(const InputTarget& target, Clock::time_point now);
    void poll(Clock::time_point now);
    void clear();
    void set_strategy(SuggestionTriggerStrategy strategy);

private:
    struct TriggerRange {
        std::size_t start = 0;
        std::size_t end = 0;
        std::wstring query;
        std::wstring intent;
    };

    bool eligible(const InputTarget& target) const;
    void hide_visible();
    void reset_target(const InputTarget& target);

    RecommendCallback recommend_;
    HideCallback hide_;
    VocabularyProvider vocabulary_provider_;
    VocabularySnapshotProvider vocabulary_snapshot_provider_;
    std::chrono::milliseconds debounce_;
    SuggestionTriggerStrategy strategy_ = SuggestionTriggerStrategy::balanced;
    std::optional<TextSnapshot> pending_;
    std::optional<TriggerRange> pending_trigger_;
    std::optional<Clock::time_point> due_;
    std::string last_target_key_;
    InputClientKind last_target_kind_ = InputClientKind::unknown;
    std::uint32_t last_process_id_ = 0;
    std::uintptr_t last_window_ = 0;
    InputRect last_edit_rect_;
    std::wstring last_text_;
    std::vector<TriggerRange> triggered_;
    std::uint64_t revision_ = 0;
    bool visible_ = false;
};

}  // namespace ohmymeme
