#include "ohmymeme/suggestion_diagnostics.h"

#include <iostream>
#include <thread>
#include <vector>

int main() {
    ohmymeme::SuggestionDiagnostics diagnostics;
    constexpr int workers = 4;
    constexpr int iterations = 1000;
    std::vector<std::thread> threads;
    for (int worker = 0; worker < workers; ++worker) {
        threads.emplace_back([&] {
            for (int index = 0; index < iterations; ++index) {
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::foreground_wake);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::editor_accepted);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::recovery_success);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::control_rejected);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::text_event);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::watchdog_recovery);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::trigger);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::empty_candidates);
                diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::stale_revision);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::no_target);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::no_text_event);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::no_trigger);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::recall_empty);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::filtered_empty);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::show_failed);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::shown);
                diagnostics.record(ohmymeme::SuggestionDiagnosticEvent::insert_failed);
            }
        });
    }
    for (auto& thread : threads) thread.join();

    const auto snapshot = diagnostics.snapshot();
    const auto expected = static_cast<std::uint64_t>(workers * iterations);
    if (snapshot.foreground_wakes != expected ||
        snapshot.editor_accepts != expected ||
        snapshot.recovery_successes != expected ||
        snapshot.control_rejections != expected ||
        snapshot.text_events != expected ||
        snapshot.watchdog_recoveries != expected ||
        snapshot.triggers != expected ||
        snapshot.empty_candidates != expected ||
        snapshot.stale_revisions != expected || snapshot.no_targets != expected ||
        snapshot.no_text_events != expected || snapshot.no_triggers != expected ||
        snapshot.recall_empty != expected || snapshot.filtered_empty != expected ||
        snapshot.show_failed != expected || snapshot.shown != expected ||
        snapshot.insert_failed != expected) {
        std::cerr << "suggestion diagnostics lost concurrent events\n";
        return 1;
    }

    diagnostics.reset();
    const auto reset = diagnostics.snapshot();
    if (reset.foreground_wakes != 0 || reset.editor_accepts != 0 ||
        reset.recovery_successes != 0 || reset.control_rejections != 0 ||
        reset.text_events != 0 || reset.watchdog_recoveries != 0 ||
        reset.triggers != 0 || reset.empty_candidates != 0 ||
        reset.stale_revisions != 0 || reset.no_targets != 0 ||
        reset.no_text_events != 0 || reset.no_triggers != 0 ||
        reset.recall_empty != 0 || reset.filtered_empty != 0 ||
        reset.show_failed != 0 || reset.shown != 0 || reset.insert_failed != 0) {
        std::cerr << "suggestion diagnostics reset failed\n";
        return 2;
    }
    return 0;
}
