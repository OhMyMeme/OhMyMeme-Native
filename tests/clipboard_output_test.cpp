#include "ohmymeme/clipboard_output.h"

#include "ohmymeme/database.h"
#include "ohmymeme/settings_api.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::string request(ohmymeme::BridgeDispatcher& bridge, const char* method,
                    nlohmann::json args = nlohmann::json::array()) {
    return bridge.dispatch(nlohmann::json{{"id", 1},
                                          {"method", method},
                                          {"args", std::move(args)}}
                               .dump());
}

nlohmann::json response(ohmymeme::BridgeDispatcher& bridge, const char* method,
                        nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(request(bridge, method, std::move(args)));
}

std::vector<unsigned char> build_wechat_candidate(
    const std::filesystem::path& path) {
    const auto absolute = std::filesystem::absolute(path).string();
    const auto xml =
        std::string("<WeChatRichEditFormat><Info version=\"1001\"></Info>") +
        "<EditElement type=\"1\" filepath=\"" + absolute +
        "\" shortcut=\"\"></EditElement></WeChatRichEditFormat>";
    std::vector<unsigned char> bytes(xml.begin(), xml.end());
    bytes.push_back(0);
    return bytes;
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeClipboardOutputTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"cache");

    const auto source = std::filesystem::path(TEST_FIXTURE_ROOT) /
                        L"cache" / L"a.png";
    const auto target = root / L"cache" / L"static.png";
    std::filesystem::copy_file(source, target);

    ohmymeme::Database database(root / L"memes.db");
    const auto id = database.add_meme("static.png", "png-hash", 16, 12, 0,
                                      "image/png", "Static");
    ohmymeme::SettingsStore settings(root / L"config.json");
    settings.update({{"copy_resize_mode", 0}});

    auto payload = ohmymeme::prepare_clipboard_payload(target);
    if (payload.dib.size() <= sizeof(BITMAPINFOHEADER) ||
        payload.hdrop.empty() || payload.custom_format != L"PNG" ||
        payload.custom_bytes.empty()) {
        return 10;
    }
    const auto qq_format = std::find_if(
        payload.named_formats.begin(), payload.named_formats.end(),
        [](const auto& format) {
            return format.name == L"QQ_Unicode_RichEdit_Format";
        });
    if (qq_format == payload.named_formats.end() ||
        qq_format->bytes.empty()) {
        return 16;
    }
    const std::string qq_xml(qq_format->bytes.begin(),
                             qq_format->bytes.end() - 1);
    if (qq_format->bytes.back() != 0 ||
        qq_xml.find("<QQRichEditFormat>") != 0 ||
        qq_xml.find("<EditElement type=\"1\"") == std::string::npos ||
        qq_xml.find("static.png") == std::string::npos ||
        qq_xml.find("</QQRichEditFormat>") == std::string::npos) {
        return 17;
    }
    const auto* info =
        reinterpret_cast<const BITMAPINFOHEADER*>(payload.dib.data());
    if (info->biWidth != 4 || info->biHeight != 3 ||
        info->biBitCount != 32) {
        return 11;
    }

    bool copied = false;
    bool hidden = false;
    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::ClipboardOutputCallbacks callbacks;
    callbacks.write = [&](const ohmymeme::ClipboardPayload& value) {
        copied = !value.dib.empty() && value.custom_format == L"PNG";
        return copied;
    };
    callbacks.hide = [&] { hidden = true; };
    ohmymeme::bind_clipboard_output_api(bridge, database, settings,
                                        root / L"cache", callbacks);

    const auto result = response(bridge, "copy_meme", {id});
    if (!result.at("ok").get<bool>() || !result.at("result").get<bool>() ||
        !copied || !hidden || database.recent(10).size() != 1) {
        return 12;
    }

    copied = false;
    hidden = false;
    callbacks.write = [](const ohmymeme::ClipboardPayload&) { return false; };
    ohmymeme::BridgeDispatcher failed_bridge;
    ohmymeme::bind_clipboard_output_api(failed_bridge, database, settings,
                                        root / L"cache", callbacks);
    database.remove_from_recent(id);
    const auto failed = response(failed_bridge, "copy_meme", {id});
    if (!failed.at("ok").get<bool>() || failed.at("result").get<bool>() ||
        hidden || !database.recent(10).empty()) {
        return 13;
    }

    const auto missing = response(bridge, "copy_meme", {999999});
    if (!missing.at("ok").get<bool>() || missing.at("result").get<bool>()) {
        return 14;
    }

    settings.update({{"copy_resize_mode", 3}, {"copy_resize_max", 2}});
    database.remove_from_recent(id);
    hidden = false;
    ohmymeme::BridgeDispatcher stego_bridge;
    ohmymeme::ClipboardOutputCallbacks stego_callbacks;
    stego_callbacks.write = [](const ohmymeme::ClipboardPayload& value) {
        return value.custom_format == L"GIF" && !value.custom_bytes.empty();
    };
    stego_callbacks.hide = [&] { hidden = true; };
    ohmymeme::bind_clipboard_output_api(stego_bridge, database, settings,
                                        root / L"cache", stego_callbacks);
    const auto stego_result = response(stego_bridge, "copy_meme", {id});
    if (!stego_result.at("result").get<bool>() || !hidden ||
        database.recent(10).size() != 1) {
        return 15;
    }

    if (GetEnvironmentVariableW(L"OHMM_MANUAL_CLIPBOARD", nullptr, 0) > 0) {
        if (GetEnvironmentVariableW(L"OHMM_MANUAL_WECHAT_CANDIDATE", nullptr,
                                   0) > 0) {
            payload.named_formats.push_back(
                {L"WeChat_RichEdit_Format", build_wechat_candidate(target)});
        }
        if (!ohmymeme::write_clipboard_payload(payload, 0)) {
            return 30;
        }
        return 0;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
