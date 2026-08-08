#include "ohmymeme/application_api.h"

namespace ohmymeme {

void bind_startup_api(BridgeDispatcher& bridge) {
    bridge.bind("get_init_data", [](const BridgeDispatcher::Json&) {
        return BridgeDispatcher::Json{
            {"memes", BridgeDispatcher::Json::array()},
            {"tags", BridgeDispatcher::Json::array()},
            {"collections", BridgeDispatcher::Json::array()},
        };
    });
    bridge.bind("rescan_cache",
                [](const BridgeDispatcher::Json&) { return true; });
    bridge.bind("run_auto_sync",
                [](const BridgeDispatcher::Json&) { return true; });
    bridge.bind("search_memes", [](const BridgeDispatcher::Json&) {
        return BridgeDispatcher::Json::array();
    });
    bridge.bind("get_tags", [](const BridgeDispatcher::Json&) {
        return BridgeDispatcher::Json::array();
    });
    bridge.bind("get_collections", [](const BridgeDispatcher::Json&) {
        return BridgeDispatcher::Json::array();
    });
    bridge.bind("check_update",
                [](const BridgeDispatcher::Json&) { return nullptr; });
}

}  // namespace ohmymeme
