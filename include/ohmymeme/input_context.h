#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ohmymeme {

enum class InputClientKind { unknown, qq, wechat };

struct InputRect {
    long left = 0;
    long top = 0;
    long right = 0;
    long bottom = 0;
};

struct InputAncestorMetadata {
    int control_type = 0;
    std::wstring class_name;
    std::wstring automation_id;
};

struct InputControlMetadata {
    InputClientKind kind = InputClientKind::unknown;
    int control_type = 0;
    std::wstring class_name;
    std::wstring automation_id;
    bool text_pattern_available = false;
    bool value_pattern_available = false;
    InputRect rect;
    InputRect window_rect;
    std::vector<InputAncestorMetadata> ancestors;
};

struct InputTarget {
    InputClientKind kind = InputClientKind::unknown;
    std::uint32_t process_id = 0;
    std::uintptr_t window = 0;
    std::uintptr_t edit_control = 0;
    std::string element_key;
    bool supported = false;
    std::string reason;
    std::wstring text;
    InputRect edit_rect;
};

InputClientKind classify_input_client(const wchar_t* executable_path);
// Classifies one top-level window by its owning executable.
InputClientKind classify_input_window(std::uintptr_t window);
// Accepts only verified QQ or WeChat conversation editors.
bool input_control_supported(const InputControlMetadata& metadata);
// Returns a non-sensitive diagnostic reason for a rejected editor.
std::string input_control_rejection_reason(
    const InputControlMetadata& metadata);
// Formats control identity without names, values, or input text.
std::string input_control_diagnostic_summary(
    const InputControlMetadata& metadata);
// Builds an identity key that remains stable across UIA wrapper/runtime-id
// changes while the same chat editor remains focused.
std::string stable_input_element_key(std::uint32_t process_id,
                                     std::uintptr_t window,
                                     const InputControlMetadata& metadata);
// Allows a bounded descendant lookup only when QQ reports its RootWebArea as
// focused instead of the verified message editor.
bool qq_descendant_editor_fallback_allowed(
    const InputControlMetadata& metadata);
bool input_target_ready(const InputTarget& target);
InputTarget inspect_foreground_input();

// Subscribes only the currently verified chat editor to UIA text changes.
class InputTextEventSubscription {
public:
    InputTextEventSubscription();
    ~InputTextEventSubscription();
    InputTextEventSubscription(const InputTextEventSubscription&) = delete;
    InputTextEventSubscription& operator=(
        const InputTextEventSubscription&) = delete;

    bool subscribe_current(const std::function<void()>& callback);
    void clear();
    [[nodiscard]] bool active() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ohmymeme
