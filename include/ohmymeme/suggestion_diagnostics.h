#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace ohmymeme {

enum class SuggestionDiagnosticEvent : std::size_t {
    foreground_wake,
    editor_accepted,
    recovery_success,
    control_rejected,
    text_event,
    watchdog_recovery,
    trigger,
    empty_candidates,
    stale_revision,
    no_target,
    no_text_event,
    no_trigger,
    recall_empty,
    filtered_empty,
    show_failed,
    shown,
    insert_failed,
    count,
};

struct SuggestionDiagnosticSnapshot {
    std::uint64_t foreground_wakes = 0;
    std::uint64_t editor_accepts = 0;
    std::uint64_t recovery_successes = 0;
    std::uint64_t control_rejections = 0;
    std::uint64_t text_events = 0;
    std::uint64_t watchdog_recoveries = 0;
    std::uint64_t triggers = 0;
    std::uint64_t empty_candidates = 0;
    std::uint64_t stale_revisions = 0;
    std::uint64_t no_targets = 0;
    std::uint64_t no_text_events = 0;
    std::uint64_t no_triggers = 0;
    std::uint64_t recall_empty = 0;
    std::uint64_t filtered_empty = 0;
    std::uint64_t show_failed = 0;
    std::uint64_t shown = 0;
    std::uint64_t insert_failed = 0;
};

// Stores privacy-safe smart-suggestion lifecycle counters.
class SuggestionDiagnostics {
public:
    void record(SuggestionDiagnosticEvent event);
    [[nodiscard]] SuggestionDiagnosticSnapshot snapshot() const;
    void reset();

private:
    static constexpr auto kCount =
        static_cast<std::size_t>(SuggestionDiagnosticEvent::count);
    std::array<std::atomic<std::uint64_t>, kCount> counters_{};
};

}  // namespace ohmymeme
