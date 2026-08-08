#pragma once

#include <string_view>

namespace ohmymeme {

struct WindowSpec {
    std::wstring_view title;
    int width;
    int height;
    bool resizable;
};

[[nodiscard]] WindowSpec main_window_spec();
[[nodiscard]] WindowSpec settings_window_spec();
// Convert a 96-DPI logical dimension to physical pixels.
[[nodiscard]] int scale_window_dimension(int logical_pixels, unsigned dpi);

}  // namespace ohmymeme
