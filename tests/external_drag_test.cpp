#include "ohmymeme/external_drag.h"

#include "ohmymeme/database.h"

#include <filesystem>
#include <fstream>
#include <vector>

namespace {

nlohmann::json call(ohmymeme::BridgeDispatcher& bridge, long long id) {
    return nlohmann::json::parse(bridge.dispatch(
        nlohmann::json{{"id", 1},
                       {"method", "begin_external_drag"},
                       {"args", nlohmann::json::array({id})}}
            .dump()));
}

}  // namespace

int main() {
    if (ohmymeme::classify_external_target(L"C:\\Program Files\\Tencent\\QQ\\QQ.exe") != "qq" ||
        ohmymeme::classify_external_target(L"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe") != "wechat" ||
        ohmymeme::classify_external_target(L"C:\\Windows\\explorer.exe") != "unknown") {
        return 9;
    }
    const ohmymeme::ExternalTargetProbe qq_target{
        "qq", L"C:\\Program Files\\Tencent\\QQ\\QQ.exe", "9.9.28", true};
    const ohmymeme::ExternalTargetProbe wechat_target{
        "wechat", L"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe",
        "4.1.11.55", true};
    if (ohmymeme::can_send_native_sticker(qq_target) ||
        ohmymeme::can_send_native_sticker(wechat_target)) {
        return 14;
    }
    const auto unverified_native =
        ohmymeme::send_native_sticker(L"missing.png", qq_target);
    if (unverified_native.ok || unverified_native.dropped ||
        unverified_native.error != "native_sticker_unverified" ||
        unverified_native.target != "qq") {
        return 15;
    }
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeExternalDragTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"cache");
    std::ofstream(root / L"cache" / L"a.png") << "file";
    ohmymeme::Database database(root / L"memes.db");
    const auto id = database.add_meme("a.png", "hash");

    bool hidden = false;
    std::vector<bool> source_drop_states;
    ohmymeme::BridgeDispatcher cancelled_bridge;
    ohmymeme::ExternalDragCallbacks cancelled;
    cancelled.start = [](const std::filesystem::path&) {
        return ohmymeme::ExternalDragResult{true, false, {}};
    };
    cancelled.hide = [&] { hidden = true; };
    cancelled.set_source_drop_enabled = [&](bool enabled) {
        source_drop_states.push_back(enabled);
    };
    ohmymeme::bind_external_drag_api(cancelled_bridge, database,
                                     root / L"cache", cancelled);
    const auto cancelled_result = call(cancelled_bridge, id).at("result");
    if (!cancelled_result.at("ok").get<bool>() ||
        cancelled_result.at("dropped").get<bool>() || hidden ||
        !database.recent(10).empty() ||
        source_drop_states != std::vector<bool>({false, true})) {
        return 10;
    }

    ohmymeme::BridgeDispatcher dropped_bridge;
    ohmymeme::ExternalDragCallbacks dropped;
    std::vector<bool> dropped_source_drop_states;
    dropped.start = [](const std::filesystem::path&) {
        return ohmymeme::ExternalDragResult{true, true, {}};
    };
    dropped.hide = [&] { hidden = true; };
    dropped.set_source_drop_enabled = [&](bool enabled) {
        dropped_source_drop_states.push_back(enabled);
    };
    ohmymeme::bind_external_drag_api(dropped_bridge, database,
                                     root / L"cache", dropped);
    const auto dropped_result = call(dropped_bridge, id).at("result");
    if (!dropped_result.at("ok").get<bool>() ||
        !dropped_result.at("dropped").get<bool>() || !hidden ||
        database.recent(10).size() != 1 ||
        dropped_source_drop_states != std::vector<bool>({false, true})) {
        return 11;
    }

    ohmymeme::BridgeDispatcher failed_bridge;
    ohmymeme::ExternalDragCallbacks failed;
    std::vector<bool> failed_source_drop_states;
    failed.start = [](const std::filesystem::path&) {
        return ohmymeme::ExternalDragResult{false, false, "drag_failed"};
    };
    failed.set_source_drop_enabled = [&](bool enabled) {
        failed_source_drop_states.push_back(enabled);
    };
    ohmymeme::bind_external_drag_api(failed_bridge, database,
                                     root / L"cache", failed);
    const auto failed_result = call(failed_bridge, id).at("result");
    if (failed_result.at("ok").get<bool>() ||
        failed_result.at("dropped").get<bool>() ||
        failed_result.at("error") != "drag_failed" ||
        failed_source_drop_states != std::vector<bool>({false, true})) {
        return 12;
    }

    const auto missing = call(dropped_bridge, 999999).at("result");
    if (missing.at("ok").get<bool>() || missing.at("dropped").get<bool>() ||
        missing.at("error") != "meme_not_found") {
        return 13;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
