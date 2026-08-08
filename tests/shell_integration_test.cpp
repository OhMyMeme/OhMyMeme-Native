#include "ohmymeme/shell_integration.h"

#include <windows.h>

#include <iostream>

int main() {
    const auto window = ohmymeme::parse_hotkey("Ctrl+Alt+N");
    if (!window ||
        window->modifiers != (MOD_CONTROL | MOD_ALT | MOD_NOREPEAT) ||
        window->virtual_key != 'N') {
        std::cerr << "default window hotkey parsing failed\n";
        return 1;
    }

    const auto quick = ohmymeme::parse_hotkey("ctrl+shift+m");
    if (!quick ||
        quick->modifiers != (MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT) ||
        quick->virtual_key != 'M') {
        std::cerr << "case-insensitive quick hotkey parsing failed\n";
        return 2;
    }

    const auto function_key = ohmymeme::parse_hotkey("Win+F12");
    if (!function_key ||
        function_key->modifiers != (MOD_WIN | MOD_NOREPEAT) ||
        function_key->virtual_key != VK_F12) {
        std::cerr << "function hotkey parsing failed\n";
        return 3;
    }

    if (ohmymeme::parse_hotkey("Ctrl+Alt").has_value() ||
        ohmymeme::parse_hotkey("Ctrl+Banana+N").has_value() ||
        ohmymeme::parse_hotkey("N+M").has_value()) {
        std::cerr << "invalid hotkey was accepted\n";
        return 4;
    }

    if (!ohmymeme::command_line_has_flag(
            L"\"C:\\Program Files\\OhMyMemeNative\\ohmymeme_native.exe\" --silent",
            L"--silent") ||
        ohmymeme::command_line_has_flag(
            L"\"C:\\Program Files\\OhMyMemeNative\\ohmymeme_native.exe\" --silent-mode",
            L"--silent")) {
        std::cerr << "command-line flag matching failed\n";
        return 5;
    }

    return 0;
}
