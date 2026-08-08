#include "ohmymeme/window_api.h"

#include <stdexcept>

namespace ohmymeme {
namespace {

int integer_arg(const BridgeDispatcher::Json& args, std::size_t index) {
    if (index >= args.size() || !args.at(index).is_number_integer()) {
        throw std::invalid_argument("window API requires integer arguments");
    }
    return args.at(index).get<int>();
}

}  // namespace

void bind_window_api(BridgeDispatcher& bridge,
                     const WindowApiCallbacks& callbacks,
                     WindowApiSurface surface) {
    if (surface != WindowApiSurface::Settings) {
        bridge.bind("hide_window", [callback = callbacks.hide](const auto& args) {
            if (!args.empty()) {
                throw std::invalid_argument("hide_window takes no arguments");
            }
            if (callback) {
                callback();
            }
            return BridgeDispatcher::Json(nullptr);
        });
        bridge.bind("open_settings",
                    [callback = callbacks.open_settings](const auto& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "open_settings takes no arguments");
                        }
                        if (callback) {
                            callback();
                        }
                        return BridgeDispatcher::Json(nullptr);
                    });
    }
    if (surface != WindowApiSurface::Main) {
        bridge.bind("close_settings",
                    [callback = callbacks.close_settings](const auto& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "close_settings takes no arguments");
                        }
                        if (callback) {
                            callback();
                        }
                        return BridgeDispatcher::Json(nullptr);
                    });
    }
    bridge.bind("move_window", [callback = callbacks.move](const auto& args) {
        if (args.size() != 2) {
            throw std::invalid_argument(
                "move_window requires two arguments");
        }
        const int dx = integer_arg(args, 0);
        const int dy = integer_arg(args, 1);
        if (callback) {
            callback(dx, dy);
        }
        return BridgeDispatcher::Json(nullptr);
    });
    bridge.bind("start_window_drag",
                [callback = callbacks.start_drag](const auto& args) {
                    if (args.size() != 3) {
                        throw std::invalid_argument(
                            "start_window_drag requires three arguments");
                    }
                    const int button = integer_arg(args, 0);
                    const int root_x = integer_arg(args, 1);
                    const int root_y = integer_arg(args, 2);
                    return callback ? callback(button, root_x, root_y) : false;
                });
}

}  // namespace ohmymeme
