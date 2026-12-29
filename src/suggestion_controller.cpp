#include "ohmymeme/suggestion_controller.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/media_transform.h"
#include "ohmymeme/settings_api.h"

#include <filesystem>
#include <utility>

namespace ohmymeme {

std::vector<INPUT> suggestion_paste_inputs() {
    std::vector<INPUT> inputs(4);
    for (auto& input : inputs) {
        input.type = INPUT_KEYBOARD;
    }
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[1].ki.wVk = 'V';
    inputs[2].ki.wVk = 'V';
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return inputs;
}

SuggestionInsertResult insert_suggestion_meme(
    Database& database, SettingsStore& settings,
    const std::filesystem::path& cache_directory, long long meme_id,
    const InputTarget& target, std::uintptr_t clipboard_owner,
    const SuggestionInsertCallbacks& callbacks) {
    const auto foreground = callbacks.foreground_window
                                ? callbacks.foreground_window
                                : [] {
                                      return reinterpret_cast<std::uintptr_t>(
                                          GetForegroundWindow());
                                  };
    const auto write = callbacks.write_clipboard
                           ? callbacks.write_clipboard
                           : [](const ClipboardPayload& payload,
                                std::uintptr_t owner) {
                                 return write_clipboard_payload(payload, owner);
                             };
    const auto send = callbacks.send_inputs
                          ? callbacks.send_inputs
                          : [](const std::vector<INPUT>& inputs) {
                                return SendInput(
                                    static_cast<UINT>(inputs.size()),
                                    const_cast<INPUT*>(inputs.data()),
                                    sizeof(INPUT));
                            };

    const auto row = database.get_by_id(meme_id);
    if (row.is_null()) {
        return {false, "meme_not_found"};
    }
    const auto path =
        cache_directory / row.at("filename").get<std::string>();
    if (!std::filesystem::is_regular_file(path)) {
        return {false, "cache_file_missing"};
    }
    if (foreground() != target.window) {
        return {false, "target_not_foreground"};
    }

    try {
        const auto config = settings.get();
        const auto prepared = prepare_copy_image(
            path, config.value("copy_resize_mode", 1),
            config.value("copy_resize_max", 200),
            std::filesystem::temp_directory_path());
        const auto payload = prepare_clipboard_payload(prepared);
        if (!write(payload, clipboard_owner)) {
            return {false, "clipboard_failed"};
        }
        if (foreground() != target.window) {
            return {false, "target_not_foreground"};
        }
        const auto inputs = suggestion_paste_inputs();
        if (send(inputs) != inputs.size()) {
            return {false, "paste_failed"};
        }
        return {true, {}};
    } catch (...) {
        return {false, "insert_failed"};
    }
}

SuggestionController::SuggestionController(
    SuggestionControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      observer_([this](const TextSnapshot& snapshot) { request(snapshot); },
                [this] { hide(); }, std::chrono::milliseconds(300),
                callbacks_.vocabulary_snapshot_provider
                    ? callbacks_.vocabulary_snapshot_provider
                    : TextObserver::VocabularySnapshotProvider(
                          [provider = callbacks_.vocabulary_provider]() {
                              if (!provider) {
                                  return TextObserver::VocabularySnapshot{};
                              }
                              return std::make_shared<const std::vector<
                                  VocabularyEntry>>(provider());
                          })) {}

void SuggestionController::set_enabled(bool enabled) {
    if (enabled_ == enabled) {
        return;
    }
    enabled_ = enabled;
    if (!enabled_) {
        observer_.clear();
        hide();
        state_ = SuggestionControllerState::disabled;
    } else if (state_ == SuggestionControllerState::disabled) {
        state_ = SuggestionControllerState::watching;
    }
}

void SuggestionController::set_trigger_strategy(
    SuggestionTriggerStrategy strategy) {
    observer_.set_strategy(strategy);
}

bool SuggestionController::tick(TextObserver::Clock::time_point now) {
    if (!enabled_ || !callbacks_.inspect) {
        return false;
    }
    const auto target = callbacks_.inspect();
    const bool ready = input_target_ready(target);
    const bool changed = ready &&
                         (target.element_key != inspected_target_key_ ||
                          target.text != inspected_text_);
    if (changed) {
        inspected_target_key_ = target.element_key;
        inspected_text_ = target.text;
        if (state_ != SuggestionControllerState::visible) {
            state_ = SuggestionControllerState::debouncing;
        }
    } else if (!ready) {
        inspected_target_key_.clear();
        inspected_text_.clear();
    }
    const bool transient_focus_loss =
        !ready && target.kind != InputClientKind::unknown &&
        target.window != 0 &&
        (target.reason == "focused_element_is_not_target_process" ||
         target.reason == "focused_element_unavailable");
    if (!transient_focus_loss) {
        observer_.update(target, now);
    }
    if (!ready) {
        if (!transient_focus_loss) {
            state_ = SuggestionControllerState::watching;
        }
    }
    observer_.poll(now);
    return ready;
}

void SuggestionController::request(const TextSnapshot& snapshot) {
    if (callbacks_.diagnostic_event) {
        callbacks_.diagnostic_event(SuggestionDiagnosticEvent::trigger);
    }
    latest_revision_ = snapshot.revision;
    state_ = SuggestionControllerState::querying;
    write_diagnostic_log("suggestion_query",
                         "queued revision=" +
                             std::to_string(snapshot.revision));
    if (callbacks_.query_async) {
        callbacks_.query_async(snapshot);
        return;
    }
    if (!callbacks_.query) {
        hide();
        return;
    }
    apply_results(snapshot, callbacks_.query(snapshot));
}

void SuggestionController::apply_results(
    const TextSnapshot& snapshot,
    std::vector<Recommendation> recommendations) {
    if (!enabled_ || snapshot.revision < latest_revision_) {
        if (callbacks_.diagnostic_event) {
            callbacks_.diagnostic_event(
                SuggestionDiagnosticEvent::stale_revision);
        }
        write_diagnostic_log("suggestion_controller",
                             "stale revision=" +
                                 std::to_string(snapshot.revision));
        return;
    }
    latest_revision_ = snapshot.revision;
    if (recommendations.empty()) {
        if (callbacks_.diagnostic_event) {
            callbacks_.diagnostic_event(
                SuggestionDiagnosticEvent::empty_candidates);
        }
        write_diagnostic_log("suggestion_controller",
                             "empty revision=" +
                                 std::to_string(snapshot.revision));
        hide();
        return;
    }
    if (!callbacks_.show || !callbacks_.show(recommendations, snapshot)) {
        if (callbacks_.diagnostic_event) {
            callbacks_.diagnostic_event(
                SuggestionDiagnosticEvent::show_failed);
        }
        write_diagnostic_log("suggestion_controller",
                             "empty_or_show_failed revision=" +
                                 std::to_string(snapshot.revision) +
                                 " count=" +
                                 std::to_string(recommendations.size()));
        hide();
        return;
    }
    if (callbacks_.diagnostic_event) {
        callbacks_.diagnostic_event(SuggestionDiagnosticEvent::shown);
    }
    write_diagnostic_log("suggestion_controller",
                         "shown revision=" +
                             std::to_string(snapshot.revision) + " count=" +
                             std::to_string(recommendations.size()));
    visible_revision_ = snapshot.revision;
    visible_target_key_ = snapshot.target_key;
    visible_snapshot_ = snapshot;
    state_ = SuggestionControllerState::visible;
}

SuggestionInsertResult SuggestionController::click(
    const SuggestionClick& click) {
    if (!enabled_ || state_ != SuggestionControllerState::visible ||
        click.target_key != visible_target_key_ || !callbacks_.inspect) {
        return {false, "target_changed"};
    }
    const auto target = callbacks_.inspect();
    if (!input_target_ready(target) ||
        target.element_key != click.target_key) {
        hide();
        return {false, "target_changed"};
    }
    state_ = SuggestionControllerState::inserting;
    if (!callbacks_.insert) {
        if (callbacks_.diagnostic_event) {
            callbacks_.diagnostic_event(
                SuggestionDiagnosticEvent::insert_failed);
        }
        state_ = SuggestionControllerState::visible;
        return {false, "insert_unavailable"};
    }
    const auto result = callbacks_.insert(click.meme_id, target);
    if (!result.ok) {
        if (callbacks_.diagnostic_event) {
            callbacks_.diagnostic_event(
                SuggestionDiagnosticEvent::insert_failed);
        }
        state_ = SuggestionControllerState::visible;
        return result;
    }
    if (callbacks_.record_use) {
        callbacks_.record_use(click.meme_id);
    }
    if (callbacks_.record_success) {
        callbacks_.record_success(click.meme_id, visible_snapshot_, target);
    }
    hide();
    return result;
}

void SuggestionController::hide() {
    if (callbacks_.hide) {
        callbacks_.hide();
    }
    visible_target_key_.clear();
    visible_revision_ = 0;
    visible_snapshot_ = {};
    if (enabled_) {
        state_ = SuggestionControllerState::hidden;
    }
}

void SuggestionController::stop() {
    enabled_ = false;
    observer_.clear();
    hide();
    latest_revision_ = 0;
    inspected_target_key_.clear();
    inspected_text_.clear();
    state_ = SuggestionControllerState::disabled;
}

SuggestionControllerState SuggestionController::state() const {
    return state_;
}

std::uint64_t SuggestionController::visible_revision() const {
    return visible_revision_;
}

}  // namespace ohmymeme
