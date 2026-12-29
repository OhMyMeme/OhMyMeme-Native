#include "ohmymeme/suggestion_diagnostics.h"

namespace ohmymeme {

void SuggestionDiagnostics::record(SuggestionDiagnosticEvent event) {
    const auto index = static_cast<std::size_t>(event);
    if (index < counters_.size()) {
        counters_[index].fetch_add(1, std::memory_order_relaxed);
    }
}

SuggestionDiagnosticSnapshot SuggestionDiagnostics::snapshot() const {
    auto value = [this](SuggestionDiagnosticEvent event) {
        return counters_[static_cast<std::size_t>(event)].load(
            std::memory_order_relaxed);
    };
    return {
        value(SuggestionDiagnosticEvent::foreground_wake),
        value(SuggestionDiagnosticEvent::editor_accepted),
        value(SuggestionDiagnosticEvent::recovery_success),
        value(SuggestionDiagnosticEvent::control_rejected),
        value(SuggestionDiagnosticEvent::text_event),
        value(SuggestionDiagnosticEvent::watchdog_recovery),
        value(SuggestionDiagnosticEvent::trigger),
        value(SuggestionDiagnosticEvent::empty_candidates),
        value(SuggestionDiagnosticEvent::stale_revision),
        value(SuggestionDiagnosticEvent::no_target),
        value(SuggestionDiagnosticEvent::no_text_event),
        value(SuggestionDiagnosticEvent::no_trigger),
        value(SuggestionDiagnosticEvent::recall_empty),
        value(SuggestionDiagnosticEvent::filtered_empty),
        value(SuggestionDiagnosticEvent::show_failed),
        value(SuggestionDiagnosticEvent::shown),
        value(SuggestionDiagnosticEvent::insert_failed),
    };
}

void SuggestionDiagnostics::reset() {
    for (auto& counter : counters_) {
        counter.store(0, std::memory_order_relaxed);
    }
}

}  // namespace ohmymeme
