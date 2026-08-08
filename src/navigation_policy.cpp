#include "ohmymeme/navigation_policy.h"

#include <windows.h>
#include <winhttp.h>

#include <limits>
#include <string_view>

namespace ohmymeme {

bool is_allowed_webview_navigation(std::wstring_view uri,
                                   unsigned short loopback_port) {
    if (uri.empty() ||
        uri.size() >
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())) {
        return false;
    }
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUserNameLength = static_cast<DWORD>(-1);
    components.dwPasswordLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(uri.data(), static_cast<DWORD>(uri.size()), 0,
                         &components)) {
        return false;
    }
    constexpr std::wstring_view loopback = L"127.0.0.1";
    return components.nScheme == INTERNET_SCHEME_HTTP &&
           components.nPort == loopback_port &&
           components.dwUserNameLength == 0 &&
           components.dwPasswordLength == 0 &&
           components.dwHostNameLength == loopback.size() &&
           _wcsnicmp(components.lpszHostName, loopback.data(),
                     loopback.size()) == 0;
}

}  // namespace ohmymeme
