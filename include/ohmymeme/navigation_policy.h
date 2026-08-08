#pragma once

#include <string_view>

namespace ohmymeme {

// Allows only the active loopback HTTP origin used by the embedded WebView.
bool is_allowed_webview_navigation(std::wstring_view uri,
                                   unsigned short loopback_port);

}  // namespace ohmymeme
