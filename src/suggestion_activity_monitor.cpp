#include "ohmymeme/suggestion_activity_monitor.h"

#include <algorithm>
#include <utility>

namespace ohmymeme {
namespace {

constexpr auto kWatchdogInterval = std::chrono::milliseconds(500);

}  // namespace

void SuggestionActivityMonitor::schedule(Clock::time_point due,
                                         std::string reason) {
    const auto position = std::upper_bound(
        pending_.begin(), pending_.end(), due,
        [](const auto& value, const auto& item) { return value < item.due; });
    pending_.insert(position, ScheduledProbe{due, std::move(reason)});
}

void SuggestionActivityMonitor::on_foreground(InputClientKind kind,
                                              std::uintptr_t window,
                                              Clock::time_point now) {
    pending_.clear();
    watchdog_due_.reset();
    editor_active_ = false;
    text_events_subscribed_ = false;
    client_ = kind;
    window_ = kind == InputClientKind::unknown ? 0 : window;
    if (active()) {
        schedule(now, "foreground");
    }
}

void SuggestionActivityMonitor::on_text_event(Clock::time_point now) {
    if (!active() || !editor_active_ || !text_events_subscribed_) return;
    schedule(now, "text_event");
}

void SuggestionActivityMonitor::on_focus_event(Clock::time_point now) {
    if (!active()) return;
    pending_.clear();
    text_events_subscribed_ = false;
    schedule(now, "focus");
    schedule(now + std::chrono::milliseconds(50), "focus_retry");
    schedule(now + std::chrono::milliseconds(150), "focus_retry");
    schedule(now + std::chrono::milliseconds(350), "focus_retry");
}

void SuggestionActivityMonitor::mark_editor_active(Clock::time_point now) {
    if (!active()) return;
    editor_active_ = true;
    watchdog_due_ = now + kWatchdogInterval;
}

void SuggestionActivityMonitor::mark_text_events_subscribed(
    Clock::time_point now) {
    if (!active() || !editor_active_) return;
    text_events_subscribed_ = true;
    watchdog_due_ = now + kWatchdogInterval;
}

void SuggestionActivityMonitor::mark_editor_inactive() {
    editor_active_ = false;
    text_events_subscribed_ = false;
    watchdog_due_.reset();
}

std::optional<SuggestionProbe> SuggestionActivityMonitor::take_due_probe(
    Clock::time_point now) {
    if (!active()) return std::nullopt;
    if (!pending_.empty() && pending_.front().due <= now) {
        auto probe = SuggestionProbe{window_, pending_.front().reason};
        pending_.pop_front();
        return probe;
    }
    if (editor_active_ && watchdog_due_ && *watchdog_due_ <= now) {
        watchdog_due_ = now + kWatchdogInterval;
        return SuggestionProbe{window_, "watchdog"};
    }
    return std::nullopt;
}

std::optional<std::chrono::milliseconds>
SuggestionActivityMonitor::next_probe_delay(Clock::time_point now) const {
    std::optional<Clock::time_point> due;
    if (!pending_.empty()) due = pending_.front().due;
    if (editor_active_ && watchdog_due_ &&
        (!due || *watchdog_due_ < *due)) {
        due = watchdog_due_;
    }
    if (!active() || !due) return std::nullopt;
    if (*due <= now) return std::chrono::milliseconds(0);
    return std::chrono::duration_cast<std::chrono::milliseconds>(*due - now);
}

bool SuggestionActivityMonitor::active() const {
    return client_ != InputClientKind::unknown && window_ != 0;
}

bool SuggestionActivityMonitor::text_events_subscribed() const {
    return text_events_subscribed_;
}

InputClientKind SuggestionActivityMonitor::client() const { return client_; }

}  // namespace ohmymeme
