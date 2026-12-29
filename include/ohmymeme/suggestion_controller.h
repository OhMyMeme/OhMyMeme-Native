#pragma once

#include "ohmymeme/recommendation_service.h"
#include "ohmymeme/clipboard_output.h"
#include "ohmymeme/suggestion_window.h"
#include "ohmymeme/suggestion_diagnostics.h"
#include "ohmymeme/text_observer.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

class Database;
class SettingsStore;

enum class SuggestionControllerState {
    disabled,
    watching,
    debouncing,
    querying,
    visible,
    inserting,
    hidden,
};

struct SuggestionInsertResult {
    bool ok = false;
    std::string error;
};

struct SuggestionInsertCallbacks {
    std::function<std::uintptr_t()> foreground_window;
    std::function<bool(const ClipboardPayload&, std::uintptr_t)>
        write_clipboard;
    std::function<unsigned(const std::vector<INPUT>&)> send_inputs;
};

// Builds the Ctrl+V input sequence used to paste without sending the message.
[[nodiscard]] std::vector<INPUT> suggestion_paste_inputs();

// Copies one meme and pastes it into the unchanged foreground input target.
SuggestionInsertResult insert_suggestion_meme(
    Database& database, SettingsStore& settings,
    const std::filesystem::path& cache_directory, long long meme_id,
    const InputTarget& target, std::uintptr_t clipboard_owner,
    const SuggestionInsertCallbacks& callbacks = {});

struct SuggestionControllerCallbacks {
    std::function<InputTarget()> inspect;
    std::function<std::vector<Recommendation>(const TextSnapshot&)> query;
    std::function<void(const TextSnapshot&)> query_async;
    std::function<bool(const std::vector<Recommendation>&,
                       const TextSnapshot&)>
        show;
    std::function<void()> hide;
    std::function<SuggestionInsertResult(long long, const InputTarget&)> insert;
    std::function<void(long long)> record_use;
    std::function<void(long long, const TextSnapshot&, const InputTarget&)>
        record_success;
    std::function<void(SuggestionDiagnosticEvent)> diagnostic_event;
    TextObserver::VocabularyProvider vocabulary_provider;
    TextObserver::VocabularySnapshotProvider vocabulary_snapshot_provider;
};

class SuggestionController {
public:
    explicit SuggestionController(SuggestionControllerCallbacks callbacks);

    void set_enabled(bool enabled);
    void set_trigger_strategy(SuggestionTriggerStrategy strategy);
    bool tick(TextObserver::Clock::time_point now);
    void apply_results(const TextSnapshot& snapshot,
                       std::vector<Recommendation> recommendations);
    SuggestionInsertResult click(const SuggestionClick& click);
    void stop();

    [[nodiscard]] SuggestionControllerState state() const;
    [[nodiscard]] std::uint64_t visible_revision() const;

private:
    void request(const TextSnapshot& snapshot);
    void hide();

    SuggestionControllerCallbacks callbacks_;
    TextObserver observer_;
    SuggestionControllerState state_ = SuggestionControllerState::disabled;
    bool enabled_ = false;
    std::uint64_t latest_revision_ = 0;
    std::uint64_t visible_revision_ = 0;
    std::string visible_target_key_;
    std::string inspected_target_key_;
    std::wstring inspected_text_;
    TextSnapshot visible_snapshot_;
};

}  // namespace ohmymeme
