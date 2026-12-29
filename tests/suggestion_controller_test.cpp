#include "ohmymeme/suggestion_controller.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/settings_api.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <optional>
#include <vector>

int main() {
    ohmymeme::clear_diagnostic_log();
    const auto paste_inputs = ohmymeme::suggestion_paste_inputs();
    if (paste_inputs.size() != 4 || paste_inputs.at(0).ki.wVk != VK_CONTROL ||
        paste_inputs.at(1).ki.wVk != 'V' ||
        (paste_inputs.at(2).ki.dwFlags & KEYEVENTF_KEYUP) == 0 ||
        paste_inputs.at(3).ki.wVk != VK_CONTROL ||
        (paste_inputs.at(3).ki.dwFlags & KEYEVENTF_KEYUP) == 0) {
        return 10;
    }
    for (const auto& input : paste_inputs) {
        if (input.ki.wVk == VK_RETURN) {
            return 11;
        }
    }

    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeSuggestionControllerTest";
    std::error_code filesystem_error;
    std::filesystem::remove_all(root, filesystem_error);
    std::filesystem::create_directories(root / L"cache");
    const auto source = std::filesystem::path(TEST_FIXTURE_ROOT) /
                        L"cache" / L"a.png";
    const auto target_file = root / L"cache" / L"suggestion.png";
    std::filesystem::copy_file(source, target_file);
    ohmymeme::Database database(root / L"memes.db");
    ohmymeme::SettingsStore settings(root / L"config.json");
    settings.update({{"copy_resize_mode", 0}});
    const auto meme_id = database.add_meme(
        "suggestion.png", "suggestion-hash", 4, 3, 0, "image/png",
        "Suggestion");
    ohmymeme::InputTarget insert_target;
    insert_target.kind = ohmymeme::InputClientKind::qq;
    insert_target.window = 123;
    insert_target.element_key = "insert-target";
    insert_target.supported = true;
    insert_target.text = L"你好";

    int clipboard_writes = 0;
    int paste_writes = 0;
    ohmymeme::SuggestionInsertCallbacks insert_callbacks;
    insert_callbacks.foreground_window = [] { return std::uintptr_t{123}; };
    insert_callbacks.write_clipboard = [&](const auto& payload,
                                           std::uintptr_t owner) {
        ++clipboard_writes;
        return owner == 456 && !payload.dib.empty() && !payload.hdrop.empty();
    };
    insert_callbacks.send_inputs = [&](const auto& inputs) {
        ++paste_writes;
        return static_cast<unsigned>(inputs.size());
    };
    auto inserted_result = ohmymeme::insert_suggestion_meme(
        database, settings, root / L"cache", meme_id, insert_target, 456,
        insert_callbacks);
    if (!inserted_result.ok || clipboard_writes != 1 || paste_writes != 1) {
        return 12;
    }

    insert_callbacks.foreground_window = [] { return std::uintptr_t{999}; };
    inserted_result = ohmymeme::insert_suggestion_meme(
        database, settings, root / L"cache", meme_id, insert_target, 456,
        insert_callbacks);
    if (inserted_result.ok ||
        inserted_result.error != "target_not_foreground" ||
        clipboard_writes != 1 || paste_writes != 1) {
        return 13;
    }

    insert_callbacks.foreground_window = [] { return std::uintptr_t{123}; };
    insert_callbacks.write_clipboard = [](const auto&, std::uintptr_t) {
        return false;
    };
    inserted_result = ohmymeme::insert_suggestion_meme(
        database, settings, root / L"cache", meme_id, insert_target, 456,
        insert_callbacks);
    if (inserted_result.ok || inserted_result.error != "clipboard_failed") {
        return 14;
    }

    insert_callbacks.write_clipboard = [](const auto&, std::uintptr_t) {
        return true;
    };
    insert_callbacks.send_inputs = [](const auto&) { return 0U; };
    inserted_result = ohmymeme::insert_suggestion_meme(
        database, settings, root / L"cache", meme_id, insert_target, 456,
        insert_callbacks);
    if (inserted_result.ok || inserted_result.error != "paste_failed") {
        return 15;
    }

    inserted_result = ohmymeme::insert_suggestion_meme(
        database, settings, root / L"cache", meme_id + 99, insert_target, 456,
        insert_callbacks);
    if (inserted_result.ok || inserted_result.error != "meme_not_found") {
        return 16;
    }

    using Clock = ohmymeme::TextObserver::Clock;
    const Clock::time_point start{};
    ohmymeme::InputTarget target;
    target.kind = ohmymeme::InputClientKind::qq;
    target.process_id = 42;
    target.window = 100;
    target.element_key = "42:1";
    target.supported = true;
    target.text = L"";
    target.edit_rect = {10, 20, 400, 80};

    int hidden = 0;
    int shown = 0;
    int inserted = 0;
    int recorded = 0;
    int learned = 0;
    int triggers = 0;
    int empty_candidates = 0;
    int stale_revisions = 0;
    int show_failures = 0;
    int shown_events = 0;
    int insert_failures = 0;
    bool insert_ok = true;
    ohmymeme::SuggestionControllerCallbacks callbacks;
    callbacks.inspect = [&] { return target; };
    callbacks.query = [](const auto&) {
        return std::vector<ohmymeme::Recommendation>{{1, 100.0, "name_exact"}};
    };
    callbacks.show = [&](const auto&, const auto&) {
        ++shown;
        return true;
    };
    callbacks.hide = [&] { ++hidden; };
    callbacks.insert = [&](long long, const auto&) {
        ++inserted;
        return ohmymeme::SuggestionInsertResult{
            insert_ok, insert_ok ? "" : "clipboard_failed"};
    };
    callbacks.record_use = [&](long long) { ++recorded; };
    callbacks.record_success =
        [&](long long, const auto&, const auto&) { ++learned; };
    callbacks.diagnostic_event = [&](auto event) {
        if (event == ohmymeme::SuggestionDiagnosticEvent::trigger) ++triggers;
        if (event == ohmymeme::SuggestionDiagnosticEvent::empty_candidates) {
            ++empty_candidates;
        }
        if (event == ohmymeme::SuggestionDiagnosticEvent::stale_revision) {
            ++stale_revisions;
        }
        if (event == ohmymeme::SuggestionDiagnosticEvent::show_failed) {
            ++show_failures;
        }
        if (event == ohmymeme::SuggestionDiagnosticEvent::shown) {
            ++shown_events;
        }
        if (event == ohmymeme::SuggestionDiagnosticEvent::insert_failed) {
            ++insert_failures;
        }
    };

    ohmymeme::SuggestionController controller(callbacks);
    if (controller.tick(start)) {
        std::cerr << "disabled controller inspected an input target\n";
        return 26;
    }
    if (controller.state() != ohmymeme::SuggestionControllerState::disabled ||
        shown != 0) {
        return 1;
    }
    controller.set_enabled(false);
    controller.set_enabled(false);
    if (hidden != 0) {
        return 18;
    }
    controller.set_enabled(true);
    if (!controller.tick(start)) {
        std::cerr << "enabled controller did not report a ready target\n";
        return 27;
    }
    target.text = L"你好";
    controller.tick(start + std::chrono::milliseconds(10));
    controller.tick(start + std::chrono::milliseconds(310));
    if (controller.state() != ohmymeme::SuggestionControllerState::visible ||
        shown != 1) {
        return 2;
    }

    controller.tick(start + std::chrono::milliseconds(400));
    if (controller.state() != ohmymeme::SuggestionControllerState::visible ||
        shown != 1) {
        return 17;
    }
    const auto hidden_before_text_change = hidden;
    target.text = L"你好世界";
    controller.tick(start + std::chrono::milliseconds(500));
    controller.tick(start + std::chrono::milliseconds(800));
    if (controller.state() != ohmymeme::SuggestionControllerState::visible ||
        hidden != hidden_before_text_change || shown != 1) {
        return 19;
    }
    target.text = L"你好世界抱抱";
    controller.tick(start + std::chrono::milliseconds(850));
    controller.tick(start + std::chrono::milliseconds(1150));
    if (controller.state() != ohmymeme::SuggestionControllerState::visible ||
        shown != 2) {
        return 20;
    }

    const ohmymeme::TextSnapshot stale{"42:1", L"旧文字", target.edit_rect, 1};
    const ohmymeme::TextSnapshot current{"42:1", L"新文字", target.edit_rect, 2};
    controller.apply_results(current, {{2, 90.0, "tag_exact"}});
    controller.apply_results(stale, {{3, 99.0, "name_exact"}});
    if (controller.visible_revision() != 2 || stale_revisions != 1) {
        return 3;
    }
    controller.apply_results(current, {});
    if (empty_candidates != 1) {
        return 28;
    }
    controller.apply_results(current, {{2, 90.0, "tag_exact"}});

    target.element_key = "42:other";
    const auto invalid = controller.click({2, "42:1"});
    if (invalid.ok || invalid.error != "target_changed" || inserted != 0 ||
        recorded != 0) {
        return 4;
    }

    target.element_key = "42:1";
    controller.apply_results(current, {{2, 90.0, "tag_exact"}});
    insert_ok = false;
    const auto failed = controller.click({2, "42:1"});
    if (failed.ok || failed.error != "clipboard_failed" || inserted != 1 ||
        recorded != 0 || learned != 0 || insert_failures != 1) {
        return 5;
    }

    insert_ok = true;
    const auto success = controller.click({2, "42:1"});
    if (!success.ok || inserted != 2 || recorded != 1 || learned != 1 ||
        controller.state() != ohmymeme::SuggestionControllerState::hidden ||
        shown_events == 0 || show_failures != 0) {
        return 6;
    }

    controller.stop();
    if (controller.state() != ohmymeme::SuggestionControllerState::disabled ||
        hidden == 0) {
        return 7;
    }

    std::optional<ohmymeme::TextSnapshot> async_snapshot;
    callbacks.query = {};
    callbacks.query_async = [&](const auto& snapshot) {
        async_snapshot = snapshot;
    };
    shown = 0;
    target.text = L"";
    ohmymeme::SuggestionController async_controller(callbacks);
    async_controller.set_enabled(true);
    async_controller.tick(start);
    target.text = L"收到";
    async_controller.tick(start + std::chrono::milliseconds(10));
    async_controller.tick(start + std::chrono::milliseconds(310));
    if (!async_snapshot ||
        async_controller.state() !=
            ohmymeme::SuggestionControllerState::querying ||
        shown != 0) {
        return 21;
    }
    async_controller.apply_results(*async_snapshot,
                                   {{4, 0.5, "semantic"}});
    if (async_controller.state() !=
            ohmymeme::SuggestionControllerState::visible ||
        shown != 1) {
        return 22;
    }

    // IME composition may briefly move UIA focus away from the chat editor.
    // That transient must not discard the editor's incremental observer state.
    auto ime_target = target;
    ime_target.text = L"";
    int ime_shown = 0;
    ohmymeme::SuggestionControllerCallbacks ime_callbacks;
    ime_callbacks.inspect = [&] { return ime_target; };
    ime_callbacks.query = [](const auto&) {
        return std::vector<ohmymeme::Recommendation>{{5, 90.0, "thanks"}};
    };
    ime_callbacks.show = [&](const auto&, const auto&) {
        ++ime_shown;
        return true;
    };
    ime_callbacks.hide = [] {};
    ohmymeme::SuggestionController ime_controller(std::move(ime_callbacks));
    ime_controller.set_enabled(true);
    ime_controller.tick(start + std::chrono::milliseconds(500));
    ime_target.text = L"";
    ime_controller.tick(start + std::chrono::milliseconds(510));
    ime_target.supported = false;
    ime_target.reason = "focused_element_is_not_target_process";
    ime_controller.tick(start + std::chrono::milliseconds(550));
    ime_target.supported = true;
    ime_target.reason = "ok";
    ime_target.text = L"谢谢";
    ime_controller.tick(start + std::chrono::milliseconds(560));
    ime_controller.tick(start + std::chrono::milliseconds(860));
    if (ime_controller.state() !=
            ohmymeme::SuggestionControllerState::visible ||
        ime_shown != 1) {
        std::cerr << "IME focus transition lost the committed phrase\n";
        return 23;
    }
    const auto diagnostic_lines = ohmymeme::diagnostic_log_lines();
    bool logged_trigger = false;
    for (const auto& line : diagnostic_lines) {
        logged_trigger = logged_trigger ||
                         line.find("suggestion_observer") !=
                             std::string::npos;
        if (line.find("谢谢") != std::string::npos) {
            std::cerr << "suggestion diagnostics leaked input text\n";
            return 24;
        }
    }
    if (!logged_trigger) {
        std::cerr << "suggestion trigger was not diagnosed\n";
        return 25;
    }
    if (triggers < 2) {
        std::cerr << "suggestion trigger diagnostics were not recorded\n";
        return 29;
    }
    async_controller.stop();
    std::filesystem::remove_all(root, filesystem_error);
    return 0;
}
