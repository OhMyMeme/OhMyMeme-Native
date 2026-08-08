#include "ohmymeme/application_api.h"

#include <nlohmann/json.hpp>

#include <string>

namespace {

nlohmann::json dispatch(ohmymeme::BridgeDispatcher& bridge,
                        std::string method,
                        nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(nlohmann::json{
        {"id", 7},
        {"method", std::move(method)},
        {"args", std::move(args)},
    }.dump()));
}

}  // namespace

int main() {
    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::bind_startup_api(bridge);

    const auto init = dispatch(bridge, "get_init_data");
    if (!init.at("ok").get<bool>()) {
        return 1;
    }
    const auto& data = init.at("result");
    if (data.at("memes") != nlohmann::json::array() ||
        data.at("tags") != nlohmann::json::array() ||
        data.at("collections") != nlohmann::json::array()) {
        return 2;
    }

    if (dispatch(bridge, "rescan_cache").at("result") != true) {
        return 3;
    }
    if (dispatch(bridge, "run_auto_sync").at("result") != true) {
        return 4;
    }
    if (dispatch(bridge, "search_memes", {"", nlohmann::json::array(), nullptr})
            .at("result") != nlohmann::json::array()) {
        return 5;
    }
    if (dispatch(bridge, "get_tags").at("result") !=
        nlohmann::json::array()) {
        return 6;
    }
    if (dispatch(bridge, "get_collections").at("result") !=
        nlohmann::json::array()) {
        return 7;
    }
    if (dispatch(bridge, "check_update").at("result") != nullptr) {
        return 8;
    }
    return 0;
}
