#pragma once

#include "ohmymeme/input_context.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

namespace ohmymeme {

struct SuggestionProbe {
    std::uintptr_t window = 0;
    std::string reason;
};

// Converts foreground/focus events into bounded input probes.
class SuggestionActivityMonitor {
public:
    using Clock = std::chrono::steady_clock;

    void on_foreground(InputClientKind kind, std::uintptr_t window,
                       Clock::time_point now);
    void on_focus_event(Clock::time_point now);
    void on_text_event(Clock::time_point now);
    void mark_editor_active(Clock::time_point now);
    void mark_text_events_subscribed(Clock::time_point now);
    void mark_editor_inactive();
    [[nodiscard]] std::optional<SuggestionProbe> take_due_probe(
        Clock::time_point now);
    [[nodiscard]] std::optional<std::chrono::milliseconds> next_probe_delay(
        Clock::time_point now) const;
    [[nodiscard]] bool active() const;
    [[nodiscard]] bool text_events_subscribed() const;
    [[nodiscard]] InputClientKind client() const;

private:
    struct ScheduledProbe {
        Clock::time_point due;
        std::string reason;
    };

    void schedule(Clock::time_point due, std::string reason);

    InputClientKind client_ = InputClientKind::unknown;
    std::uintptr_t window_ = 0;
    bool editor_active_ = false;
    bool text_events_subscribed_ = false;
    std::optional<Clock::time_point> watchdog_due_;
    std::deque<ScheduledProbe> pending_;
};

}  // namespace ohmymeme
