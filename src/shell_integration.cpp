#include "ohmymeme/shell_integration.h"

#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <vector>

namespace ohmymeme {
namespace {

std::string normalize(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        if (!std::isspace(static_cast<unsigned char>(character))) {
            result.push_back(static_cast<char>(
                std::toupper(static_cast<unsigned char>(character))));
        }
    }
    return result;
}

std::vector<std::string> split(std::string_view value) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= value.size()) {
        const auto end = value.find('+', start);
        parts.push_back(normalize(value.substr(
            start, end == std::string_view::npos ? value.size() - start
                                                  : end - start)));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return parts;
}

std::optional<UINT> virtual_key(std::string_view value) {
    if (value.size() == 1) {
        const unsigned char key = static_cast<unsigned char>(value.front());
        if (std::isalnum(key)) {
            return static_cast<UINT>(std::toupper(key));
        }
    }
    if (value.size() >= 2 && value.front() == 'F') {
        try {
            const int number = std::stoi(std::string(value.substr(1)));
            if (number >= 1 && number <= 24) {
                return static_cast<UINT>(VK_F1 + number - 1);
            }
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<HotkeySpec> parse_hotkey(std::string_view value) {
    const auto parts = split(value);
    if (parts.size() < 2) {
        return std::nullopt;
    }
    HotkeySpec result;
    bool has_key = false;
    for (const auto& part : parts) {
        if (part.empty()) {
            return std::nullopt;
        }
        if (part == "CTRL" || part == "CONTROL") {
            result.modifiers |= MOD_CONTROL;
        } else if (part == "ALT") {
            result.modifiers |= MOD_ALT;
        } else if (part == "SHIFT") {
            result.modifiers |= MOD_SHIFT;
        } else if (part == "WIN" || part == "WINDOWS") {
            result.modifiers |= MOD_WIN;
        } else {
            const auto key = virtual_key(part);
            if (!key || has_key) {
                return std::nullopt;
            }
            result.virtual_key = *key;
            has_key = true;
        }
    }
    if (!has_key || result.modifiers == 0) {
        return std::nullopt;
    }
    result.modifiers |= MOD_NOREPEAT;
    return result;
}

bool command_line_has_flag(std::wstring_view command_line,
                           std::wstring_view flag) {
    std::wstring mutable_line(command_line);
    int count = 0;
    wchar_t** arguments = CommandLineToArgvW(mutable_line.c_str(), &count);
    if (arguments == nullptr) {
        return false;
    }
    bool found = false;
    for (int index = 1; index < count; ++index) {
        if (flag == arguments[index]) {
            found = true;
            break;
        }
    }
    LocalFree(arguments);
    return found;
}

}  // namespace ohmymeme
