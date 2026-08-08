#pragma once

#include <filesystem>

namespace ohmymeme {

// Keeps WebView2 profile data with the Native user data, not installed files.
std::filesystem::path webview_user_data_path(
    const std::filesystem::path& data_directory);

// Reports whether the Native app owns its current-user startup entry.
bool auto_start_enabled();

// Creates or removes the current-user startup entry without elevation.
void set_auto_start(bool enabled, bool silent,
                    const std::filesystem::path& executable);

}  // namespace ohmymeme
