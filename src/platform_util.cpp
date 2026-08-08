#include "ohmymeme/platform_util.h"

#include <windows.h>

#include <stdexcept>
#include <string>

namespace ohmymeme {
namespace {

constexpr wchar_t kRunKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kValueName[] = L"OhMyMemeNative";

}  // namespace

std::filesystem::path webview_user_data_path(
    const std::filesystem::path& data_directory) {
    return data_directory / L"WebView2";
}

bool auto_start_enabled() {
    DWORD type = 0;
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName,
                        RRF_RT_REG_SZ, &type, nullptr, &size) == ERROR_SUCCESS;
}

void set_auto_start(bool enabled, bool silent,
                    const std::filesystem::path& executable) {
    HKEY key = nullptr;
    const LSTATUS opened = RegCreateKeyExW(
        HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
        nullptr);
    if (opened != ERROR_SUCCESS) {
        throw std::runtime_error("failed to open startup registry key");
    }
    LSTATUS result = ERROR_SUCCESS;
    if (enabled) {
        std::wstring command = L"\"" + executable.wstring() + L"\"";
        if (silent) {
            command += L" --silent";
        }
        result = RegSetValueExW(
            key, kValueName, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(command.c_str()),
            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, kValueName);
        if (result == ERROR_FILE_NOT_FOUND) {
            result = ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) {
        throw std::runtime_error("failed to update startup registry value");
    }
}

}  // namespace ohmymeme
