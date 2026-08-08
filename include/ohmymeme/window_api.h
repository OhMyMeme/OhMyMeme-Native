#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <functional>

namespace ohmymeme {

struct WindowApiCallbacks {
    std::function<void()> hide;
    std::function<void()> open_settings;
    std::function<void()> close_settings;
    std::function<void(int, int)> move;
    std::function<bool(int, int, int)> start_drag;
};

enum class WindowApiSurface { All, Main, Settings };

// Binds window lifecycle and movement methods to a bridge dispatcher.
void bind_window_api(BridgeDispatcher& bridge,
                     const WindowApiCallbacks& callbacks,
                     WindowApiSurface surface = WindowApiSurface::All);

}  // namespace ohmymeme
