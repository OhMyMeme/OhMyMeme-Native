#include "ohmymeme/window_spec.h"

namespace ohmymeme {

WindowSpec main_window_spec() {
    return {L"OhMyMeme Native", 700, 500, true};
}

WindowSpec settings_window_spec() {
    return {L"设置 - OhMyMeme Native", 460, 560, false};
}

int scale_window_dimension(int logical_pixels, unsigned dpi) {
    if (logical_pixels <= 0 || dpi == 0) {
        return logical_pixels;
    }
    return static_cast<int>((static_cast<long long>(logical_pixels) * dpi + 48) /
                            96);
}

}  // namespace ohmymeme
