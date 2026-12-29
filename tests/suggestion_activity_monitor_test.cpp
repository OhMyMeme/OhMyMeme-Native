#include "ohmymeme/suggestion_activity_monitor.h"

#include <chrono>
#include <iostream>

int main() {
    using namespace std::chrono_literals;
    using ohmymeme::InputClientKind;
    using ohmymeme::SuggestionActivityMonitor;

    SuggestionActivityMonitor monitor;
    const auto start = SuggestionActivityMonitor::Clock::time_point{};

    monitor.on_foreground(InputClientKind::unknown, 10, start);
    if (monitor.active() || monitor.take_due_probe(start).has_value()) {
        std::cerr << "unknown foreground did not remain asleep\n";
        return 1;
    }

    monitor.on_foreground(InputClientKind::qq, 20, start);
    if (monitor.next_probe_delay(start) != 0ms) {
        std::cerr << "immediate foreground probe delay is wrong\n";
        return 2;
    }
    const auto immediate = monitor.take_due_probe(start);
    if (!monitor.active() || !immediate || immediate->window != 20 ||
        immediate->reason != "foreground") {
        std::cerr << "QQ foreground did not schedule immediate probe\n";
        return 3;
    }

    monitor.on_focus_event(start + 10ms);
    if (monitor.text_events_subscribed()) {
        std::cerr << "focus change retained a stale text subscription\n";
        return 4;
    }
    if (monitor.next_probe_delay(start + 11ms) != 0ms) {
        std::cerr << "focus probe was not immediately due\n";
        return 5;
    }
    const auto focus_now = monitor.take_due_probe(start + 10ms);
    const auto focus_50 = monitor.take_due_probe(start + 60ms);
    const auto focus_150 = monitor.take_due_probe(start + 160ms);
    const auto focus_350 = monitor.take_due_probe(start + 360ms);
    if (!focus_now || !focus_50 || !focus_150 || !focus_350 ||
        focus_now->reason != "focus" || focus_50->reason != "focus_retry" ||
        focus_150->reason != "focus_retry" ||
        focus_350->reason != "focus_retry") {
        std::cerr << "focus recovery schedule is incomplete\n";
        return 6;
    }

    monitor.mark_editor_active(start + 400ms);
    monitor.mark_text_events_subscribed(start + 400ms);
    monitor.on_text_event(start + 450ms);
    const auto text_event = monitor.take_due_probe(start + 450ms);
    if (!text_event || text_event->reason != "text_event") {
        std::cerr << "UIA text event did not schedule an immediate probe\n";
        return 7;
    }
    if (monitor.take_due_probe(start + 899ms).has_value()) {
        std::cerr << "watchdog fired too early\n";
        return 8;
    }
    const auto watchdog = monitor.take_due_probe(start + 900ms);
    if (!watchdog || watchdog->reason != "watchdog") {
        std::cerr << "active editor watchdog was not scheduled\n";
        return 9;
    }
    if (!monitor.text_events_subscribed()) {
        std::cerr << "text event subscription state was lost\n";
        return 10;
    }

    monitor.on_foreground(InputClientKind::unknown, 30, start + 1s);
    if (monitor.active() || monitor.text_events_subscribed() ||
        monitor.take_due_probe(start + 5s).has_value()) {
        std::cerr << "leaving target client did not stop monitoring\n";
        return 11;
    }

    return 0;
}
