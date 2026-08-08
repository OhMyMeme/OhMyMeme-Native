#include "ohmymeme/window_api.h"

#include <nlohmann/json.hpp>

#include <string>

namespace {

nlohmann::json dispatch(ohmymeme::BridgeDispatcher& bridge,
                        std::string method,
                        nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(nlohmann::json{
        {"id", 11},
        {"method", std::move(method)},
        {"args", std::move(args)},
    }.dump()));
}

}  // namespace

int main() {
    int hidden = 0;
    int opened = 0;
    int closed = 0;
    int moved_x = 0;
    int moved_y = 0;
    int drag_button = 0;

    ohmymeme::WindowApiCallbacks callbacks;
    callbacks.hide = [&] { ++hidden; };
    callbacks.open_settings = [&] { ++opened; };
    callbacks.close_settings = [&] { ++closed; };
    callbacks.move = [&](int x, int y) {
        moved_x += x;
        moved_y += y;
    };
    callbacks.start_drag = [&](int button, int, int) {
        drag_button = button;
        return false;
    };

    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::bind_window_api(bridge, callbacks);

    if (dispatch(bridge, "hide_window").at("result") != nullptr || hidden != 1) {
        return 1;
    }
    if (dispatch(bridge, "open_settings").at("result") != nullptr || opened != 1) {
        return 2;
    }
    if (dispatch(bridge, "close_settings").at("result") != nullptr || closed != 1) {
        return 3;
    }
    if (dispatch(bridge, "move_window", {12, -7}).at("result") != nullptr ||
        moved_x != 12 || moved_y != -7) {
        return 4;
    }
    if (dispatch(bridge, "start_window_drag", {1, 400, 300}).at("result") !=
            false ||
        drag_button != 1) {
        return 5;
    }
    if (dispatch(bridge, "move_window", {"bad", 1}).at("ok") != false) {
        return 6;
    }
    ohmymeme::BridgeDispatcher main_bridge;
    ohmymeme::bind_window_api(main_bridge, callbacks,
                              ohmymeme::WindowApiSurface::Main);
    if (dispatch(main_bridge, "close_settings").at("ok") ||
        !dispatch(main_bridge, "hide_window").at("ok") ||
        !dispatch(main_bridge, "open_settings").at("ok")) {
        return 7;
    }
    ohmymeme::BridgeDispatcher settings_bridge;
    ohmymeme::bind_window_api(settings_bridge, callbacks,
                              ohmymeme::WindowApiSurface::Settings);
    if (!dispatch(settings_bridge, "close_settings").at("ok") ||
        dispatch(settings_bridge, "hide_window").at("ok") ||
        dispatch(settings_bridge, "open_settings").at("ok")) {
        return 8;
    }
    return 0;
}
