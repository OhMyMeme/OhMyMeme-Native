#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

namespace ohmymeme {

struct HotkeySpec {
    UINT modifiers = 0;
    UINT virtual_key = 0;
};

// Parses user-facing hotkey text into RegisterHotKey values.
std::optional<HotkeySpec> parse_hotkey(std::string_view value);

// Matches an exact argument while respecting quoted executable paths.
bool command_line_has_flag(std::wstring_view command_line,
                           std::wstring_view flag);

}  // namespace ohmymeme
