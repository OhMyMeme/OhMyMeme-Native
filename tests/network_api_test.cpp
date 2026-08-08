#include "ohmymeme/network_api.h"

#include "ohmymeme/database.h"
#include "ohmymeme/settings_api.h"

#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

nlohmann::json call(ohmymeme::BridgeDispatcher& bridge,
                    const std::string& method,
                    nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(
        nlohmann::json{{"id", 1}, {"method", method}, {"args", args}}.dump()));
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeNetworkApiTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    ohmymeme::Database database(root / L"memes.db");
    ohmymeme::SettingsStore settings(root / L"config.json");
    const auto cache = root / L"cache";
    const auto manifest = root / L"meme-index.json";
    const auto fixture = std::filesystem::path(TEST_FIXTURE_ROOT) /
                         L"cache" / L"a.png";

    int connectivity_calls = 0;
    int download_calls = 0;
    std::string downloaded_url;
    std::string logged_message;
    std::string logged_level;

    ohmymeme::NetworkApiCallbacks callbacks;
    callbacks.check_connectivity = [&] {
        ++connectivity_calls;
        return nlohmann::json{{"ok", true}, {"latency", "12ms"}};
    };
    callbacks.download = [&](const std::string& url) {
        ++download_calls;
        downloaded_url = url;
        const auto downloaded_fixture =
            std::filesystem::path(TEST_FIXTURE_ROOT) / L"cache" / L"b.gif";
        std::ifstream input(downloaded_fixture, std::ios::binary);
        std::vector<unsigned char> bytes(
            (std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>());
        return ohmymeme::DownloadResponse{std::move(bytes), "image/gif"};
    };
    callbacks.log = [&](const std::string& message, const std::string& level) {
        logged_message = message;
        logged_level = level;
    };

    ohmymeme::BridgeDispatcher main_bridge;
    ohmymeme::bind_network_api(main_bridge, database, settings, cache, manifest,
                               callbacks, true);
    const auto connectivity = call(main_bridge, "check_connectivity");
    if (!connectivity.at("ok") || !connectivity.at("result").at("ok") ||
        connectivity.at("result").at("latency") != "12ms" ||
        connectivity_calls != 1) {
        return 1;
    }

    const auto logged = call(main_bridge, "log", {"hello", "warning"});
    if (!logged.at("ok") || !logged.at("result").is_null() ||
        logged_message != "hello" || logged_level != "warning") {
        return 2;
    }

    const auto local_url = std::string("file:///") + fixture.generic_string();
    const auto local = call(main_bridge, "download_original_image", {local_url});
    if (!local.at("ok") || !local.at("result").at("ok") ||
        local.at("result").at("id").get<long long>() <= 0 ||
        database.count() != 1) {
        return 3;
    }

    const auto disabled = call(main_bridge, "download_original_image",
                               {"https://example.invalid/image@100w.png"});
    if (!disabled.at("ok") || disabled.at("result").at("ok") ||
        disabled.at("result").at("error") != "功能未启用" ||
        download_calls != 0) {
        return 4;
    }

    settings.update({{"try_original_image", true}});
    callbacks.check_connectivity = [] {
        return nlohmann::json{{"ok", false}, {"latency", ""}};
    };
    ohmymeme::BridgeDispatcher offline_bridge;
    ohmymeme::bind_network_api(offline_bridge, database, settings, cache,
                               manifest, callbacks, true);
    const auto offline = call(offline_bridge, "download_original_image",
                              {"https://example.invalid/image.png"});
    if (!offline.at("ok") || offline.at("result").at("ok") ||
        offline.at("result").at("error") != "无网络连接") {
        return 5;
    }

    callbacks.check_connectivity = [] {
        return nlohmann::json{{"ok", true}, {"latency", "8ms"}};
    };
    ohmymeme::BridgeDispatcher remote_bridge;
    ohmymeme::bind_network_api(remote_bridge, database, settings, cache,
                               manifest, callbacks, true);
    const auto remote = call(remote_bridge, "download_original_image",
                             {"https://example.invalid/new@320w"});
    if (!remote.at("ok") || !remote.at("result").at("ok") ||
        remote.at("result").at("id").get<long long>() <= 0 ||
        downloaded_url != "https://example.invalid/new" ||
        download_calls != 1 || database.count() != 2) {
        return 6;
    }

    ohmymeme::BridgeDispatcher settings_bridge;
    ohmymeme::bind_network_api(settings_bridge, database, settings, cache,
                               manifest, callbacks, false);
    if (!call(settings_bridge, "check_connectivity").at("ok") ||
        call(settings_bridge, "download_original_image").at("ok")) {
        return 7;
    }
    if (!call(settings_bridge, "log", {"settings failure", "error"}).at("ok")) {
        return 11;
    }

    const auto empty_log_path = root / L"empty-log.txt";
    ohmymeme::NetworkApiCallbacks empty_callbacks;
    empty_callbacks.choose_log_output = [&empty_log_path] {
        return empty_log_path;
    };
    ohmymeme::BridgeDispatcher empty_export_bridge;
    ohmymeme::bind_network_api(empty_export_bridge, database, settings, cache,
                               manifest, empty_callbacks, false);
    const auto empty_exported = call(empty_export_bridge, "export_logs");
    std::ifstream empty_log_file(empty_log_path, std::ios::binary);
    const std::string empty_log_text{
        std::istreambuf_iterator<char>(empty_log_file),
        std::istreambuf_iterator<char>()};
    if (!empty_exported.at("ok") || !empty_exported.at("result").at("ok") ||
        empty_log_text.find("OhMyMeme Native diagnostics") ==
            std::string::npos ||
        empty_log_text.find("windows_version=") == std::string::npos) {
        std::cerr << "empty export result=" << empty_exported.dump()
                  << " text=" << empty_log_text << '\n';
        return 8;
    }

    const auto log_path = root / L"exported-log.txt";
    ohmymeme::NetworkApiCallbacks buffered_callbacks;
    buffered_callbacks.choose_log_output = [&log_path] { return log_path; };
    ohmymeme::BridgeDispatcher buffered_main;
    ohmymeme::bind_network_api(buffered_main, database, settings, cache,
                               manifest, {}, true);
    if (!call(buffered_main, "log", {"export me", "debug"}).at("ok") ||
        !call(buffered_main, "log",
              {"ftp_password=ftp-secret s3_access_key=s3-access "
               "s3_secret_key=s3-secret r2_access_key_id=r2-access "
               "r2_secret_access_key=r2-secret "
               "webdav_password=webdav-secret",
               "error"})
             .at("ok") ||
        !call(buffered_main, "log",
              {"dpapi:protected-value", "error"})
             .at("ok") ||
        !call(buffered_main, "log",
              {"Authorization: AWS4-HMAC-SHA256 Credential=auth-secret",
               "error"})
             .at("ok") ||
        !call(buffered_main, "log",
              {"https://example.invalid/?X-Amz-Signature=signature-secret&"
               "X-Amz-Credential=credential-secret&"
               "X-Amz-Security-Token=token-secret",
               "error"})
             .at("ok")) {
        return 9;
    }
    ohmymeme::BridgeDispatcher export_bridge;
    ohmymeme::bind_network_api(export_bridge, database, settings, cache,
                               manifest, buffered_callbacks, false);
    const auto exported = call(export_bridge, "export_logs");
    std::ifstream exported_file(log_path, std::ios::binary);
    const std::string exported_text{
        std::istreambuf_iterator<char>(exported_file),
        std::istreambuf_iterator<char>()};
    if (!exported.at("ok") || !exported.at("result").at("ok") ||
        exported.at("result").at("count").get<int>() < 5 ||
        exported_text.find("[debug] [frontend] export me") ==
            std::string::npos ||
        exported_text.find("ftp-secret") != std::string::npos ||
        exported_text.find("s3-access") != std::string::npos ||
        exported_text.find("s3-secret") != std::string::npos ||
        exported_text.find("r2-access") != std::string::npos ||
        exported_text.find("r2-secret") != std::string::npos ||
        exported_text.find("webdav-secret") != std::string::npos ||
        exported_text.find("auth-secret") != std::string::npos ||
        exported_text.find("signature-secret") != std::string::npos ||
        exported_text.find("credential-secret") != std::string::npos ||
        exported_text.find("token-secret") != std::string::npos ||
        exported_text.find("protected-value") != std::string::npos ||
        exported_text.find("[redacted]") == std::string::npos) {
        std::cerr << "buffered export result=" << exported.dump()
                  << " text=" << exported_text << '\n';
        return 10;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
