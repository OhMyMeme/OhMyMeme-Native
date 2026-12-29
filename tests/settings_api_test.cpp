#include "ohmymeme/settings_api.h"

#include "ohmymeme/product_metadata.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

nlohmann::json dispatch(ohmymeme::BridgeDispatcher& bridge,
                        std::string method,
                        nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(nlohmann::json{
        {"id", 17},
        {"method", std::move(method)},
        {"args", std::move(args)},
    }.dump()));
}

std::filesystem::path test_root() {
    return std::filesystem::temp_directory_path() /
           "ohmymeme-native-settings-api-test";
}

int run_upgrade_probe(const std::filesystem::path& path,
                      const std::string& machine_id) {
    ohmymeme::SettingsStore migrated(path, machine_id);
    const auto values = migrated.get();
    if (values.at("ftp_password") != "native-secret" ||
        values.at("webdav_password") != "native-secret") {
        return 30;
    }
    migrated.update(nlohmann::json::object());
    auto backup_path = path;
    backup_path += ".pre-dpapi.bak";
    std::ifstream persisted_input(path, std::ios::binary);
    const auto persisted = nlohmann::json::parse(persisted_input);
    if (!std::filesystem::is_regular_file(backup_path) ||
        persisted.contains("credential_reentry_required") ||
        !persisted.at("ftp_password").get<std::string>().starts_with(
            "dpapi:") ||
        !persisted.at("webdav_password").get<std::string>().starts_with(
            "dpapi:")) {
        return 31;
    }
    persisted_input.close();
    ohmymeme::SettingsStore reloaded(path, machine_id);
    if (reloaded.get().at("ftp_password") != "native-secret" ||
        reloaded.get().at("webdav_password") != "native-secret") {
        return 32;
    }
    std::cout << nlohmann::json{{"ok", true},
                                {"backup", backup_path.string()},
                                {"dpapi", true}}
                     .dump()
              << '\n';
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--upgrade-probe") {
        return run_upgrade_probe(argv[2], argv[3]);
    }
    const auto root = test_root();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto path = root / "config.json";

    {
        ohmymeme::SettingsStore store(path);
        ohmymeme::BridgeDispatcher bridge;
        bool auto_start = false;
        bool silent_start = false;
        int refreshes = 0;
        long long restored_collection = 0;
        ohmymeme::SettingsApiCallbacks callbacks;
        callbacks.get_auto_start = [&auto_start] { return auto_start; };
        callbacks.set_auto_start = [&auto_start, &silent_start](bool enabled,
                                                                bool silent) {
            auto_start = enabled;
            silent_start = silent;
        };
        callbacks.refresh_main = [&refreshes] { ++refreshes; };
        callbacks.get_hidden_collections = [] {
            return nlohmann::json::array(
                {{{"id", -1}, {"name", "All"}, {"kind", "system"}}});
        };
        callbacks.set_collection_hidden =
            [&restored_collection](long long id, bool hidden) {
                restored_collection = hidden ? 0 : id;
                return nlohmann::json{{"ok", true}};
            };
        ohmymeme::bind_settings_api(bridge, store, callbacks);

        const auto defaults = dispatch(bridge, "get_settings").at("result");
        if (!defaults.contains("system_notifications_enabled") ||
            defaults.at("hotkey") != "Ctrl+Alt+N" ||
            defaults.at("quick_collect_hotkey") != "Ctrl+Alt+M" ||
            defaults.at("copy_resize_mode") != 1 ||
            defaults.at("ftp_port") != 21 ||
            defaults.at("qqnt_auto_sync_accounts") != nlohmann::json::array() ||
            defaults.at("wechat_auto_sync_enabled") != false ||
            defaults.at("wechat_auto_sync_accounts") != nlohmann::json::array() ||
            defaults.at("wechat_last_auto_sync_date") != "" ||
            defaults.at("system_notifications_enabled") != true ||
            defaults.at("smart_suggestion_enabled") != false ||
            defaults.at("qq_native_suggestion_disabled") != false ||
            defaults.at("wechat_native_suggestion_disabled") != false) {
            return 1;
        }

        const auto save = dispatch(
            bridge, "save_settings",
            nlohmann::json::array(
                {nlohmann::json{{"hotkey", "Ctrl+Shift+M"},
                                {"sync_threads", 7},
                                {"auto_start", true},
                                {"silent_start", true},
                                {"ftp_password", "ftp-secret-value"},
                                {"s3_secret_key", "s3-secret-value"},
                                {"qqnt_auto_sync_accounts",
                                 {"10001", "10002"}},
                                {"wechat_auto_sync_enabled", true},
                                {"wechat_auto_sync_accounts", {"wxid_a", "wxid_b"}},
                                {"system_notifications_enabled", false}}}));
        if (!save.at("ok").get<bool>()) {
            return 2;
        }
        if (save.at("result") != nullptr) {
            return 8;
        }
        if (!std::filesystem::is_regular_file(path)) {
            return 9;
        }
        std::ifstream persisted_input(path, std::ios::binary);
        const std::string persisted(
            (std::istreambuf_iterator<char>(persisted_input)),
            std::istreambuf_iterator<char>());
        const auto persisted_json = nlohmann::json::parse(persisted);
        if (persisted.find("ftp-secret-value") != std::string::npos ||
            persisted.find("s3-secret-value") != std::string::npos ||
            !persisted_json.at("ftp_password").is_string() ||
            !persisted_json.at("ftp_password")
                 .get<std::string>()
                 .starts_with("dpapi:")) {
            return 13;
        }
        persisted_input.close();

        const auto changed = dispatch(bridge, "get_settings").at("result");
        if (changed.at("hotkey") != "Ctrl+Shift+M" ||
            changed.contains("sync_threads") ||
            changed.at("ftp_port") != 21 ||
            changed.at("auto_start") != true || !silent_start ||
            changed.at("system_notifications_enabled") != false ||
            store.get().at("sync_threads") != 7 || refreshes != 1) {
            return 3;
        }

        const auto empty_sync_save = dispatch(
            bridge, "save_settings",
            nlohmann::json::array(
                {nlohmann::json{{"qqnt_auto_sync_enabled", true},
                                {"qqnt_auto_sync_accounts",
                                 nlohmann::json::array()},
                                {"wechat_auto_sync_enabled", true},
                                {"wechat_auto_sync_accounts",
                                 nlohmann::json::array()}}}));
        if (!empty_sync_save.at("ok").get<bool>() ||
            store.get().at("qqnt_auto_sync_enabled") != false ||
            store.get().at("wechat_auto_sync_enabled") != false ||
            !store.get().at("qqnt_auto_sync_accounts").empty() ||
            !store.get().at("wechat_auto_sync_accounts").empty()) {
            return 33;
        }

        if (dispatch(bridge, "save_settings",
                     nlohmann::json::array({"invalid"}))
                .at("ok") != false) {
            return 4;
        }
        if (dispatch(bridge, "get_current_version").at("result") !=
            std::string(ohmymeme::product::version)) {
            return 5;
        }
        if (dispatch(bridge, "get_hidden_collections").at("result").size() !=
                1 ||
            !dispatch(bridge, "set_collection_hidden", {-1, false})
                 .at("result")
                 .at("ok") ||
            restored_collection != -1 || refreshes != 3) {
            return 22;
        }
    }

    {
        ohmymeme::SettingsStore reloaded(path);
        ohmymeme::BridgeDispatcher bridge;
        int refreshes = 0;
        int visibility_resets = 0;
        ohmymeme::SettingsApiCallbacks callbacks;
        callbacks.refresh_main = [&refreshes] { ++refreshes; };
        callbacks.reset_collection_visibility = [&visibility_resets] {
            ++visibility_resets;
        };
        ohmymeme::bind_settings_api(bridge, reloaded, callbacks);
        const auto loaded = dispatch(bridge, "get_settings").at("result");
        if (loaded.at("hotkey") != "Ctrl+Shift+M" ||
            loaded.contains("sync_threads") ||
            loaded.at("ftp_password") != "ftp-secret-value" ||
            loaded.at("s3_secret_key") != "s3-secret-value") {
            return 6;
        }

        const auto reset = dispatch(bridge, "reset_settings").at("result");
        if (reset.at("hotkey") != "Ctrl+Alt+N" ||
            reset.at("quick_collect_hotkey") != "Ctrl+Alt+M" ||
            reset.at("copy_resize_mode") != 1 ||
            !reset.contains("system_notifications_enabled") ||
            reset.at("system_notifications_enabled") != true ||
            reset.at("grouping_mode") != "auto" || refreshes != 1 ||
            visibility_resets != 1) {
            return 7;
        }
    }

    {
        const auto conflict_path = root / "hotkey-conflict.json";
        ohmymeme::SettingsStore conflict_store(conflict_path);
        ohmymeme::BridgeDispatcher save_bridge;
        ohmymeme::SettingsApiCallbacks save_callbacks;
        save_callbacks.hotkey_changed = [](const std::string&) {
            throw std::runtime_error("hotkey_conflict");
        };
        ohmymeme::bind_settings_api(save_bridge, conflict_store, save_callbacks);
        const auto save_conflict = dispatch(
            save_bridge, "save_settings",
            nlohmann::json::array(
                {nlohmann::json{{"hotkey", "Ctrl+Shift+X"}}}));
        if (!save_conflict.at("ok") ||
            save_conflict.at("result").at("ok") != false ||
            save_conflict.at("result").at("error") != "hotkey_conflict" ||
            save_conflict.at("result").at("field") != "hotkey" ||
            conflict_store.get().at("hotkey") != "Ctrl+Alt+N") {
            return 17;
        }

        conflict_store.update({{"hotkey", "Ctrl+Shift+X"}});
        ohmymeme::BridgeDispatcher reset_bridge;
        ohmymeme::SettingsApiCallbacks reset_callbacks;
        reset_callbacks.hotkey_changed = [](const std::string& value) {
            if (value == "Ctrl+Alt+N") {
                throw std::runtime_error("hotkey_conflict");
            }
        };
        ohmymeme::bind_settings_api(reset_bridge, conflict_store,
                                    reset_callbacks);
        const auto reset_conflict =
            dispatch(reset_bridge, "reset_settings");
        if (!reset_conflict.at("ok") ||
            reset_conflict.at("result").at("ok") != false ||
            reset_conflict.at("result").at("error") != "hotkey_conflict" ||
            reset_conflict.at("result").at("field") != "hotkey" ||
            conflict_store.get().at("hotkey") != "Ctrl+Shift+X") {
            return 18;
        }

        const auto pair_path = root / "hotkey-pair-conflict.json";
        ohmymeme::SettingsStore pair_store(pair_path);
        ohmymeme::BridgeDispatcher pair_bridge;
        std::string active_window = "Ctrl+Alt+N";
        std::string active_quick = "Ctrl+Alt+M";
        ohmymeme::SettingsApiCallbacks pair_callbacks;
        pair_callbacks.hotkey_changed = [&active_window](const std::string& value) {
            active_window = value;
        };
        pair_callbacks.quick_collect_hotkey_changed =
            [&active_quick](const std::string& value) {
                if (value == "Ctrl+Shift+Y") {
                    throw std::runtime_error("hotkey_conflict");
                }
                active_quick = value;
            };
        ohmymeme::bind_settings_api(pair_bridge, pair_store, pair_callbacks);
        const auto pair_conflict = dispatch(
            pair_bridge, "save_settings",
            nlohmann::json::array(
                {nlohmann::json{{"hotkey", "Ctrl+Shift+X"},
                                {"quick_collect_hotkey", "Ctrl+Shift+Y"}}}));
        if (!pair_conflict.at("ok") ||
            pair_conflict.at("result").at("ok") != false ||
            pair_conflict.at("result").at("field") !=
                "quick_collect_hotkey" ||
            pair_store.get().at("hotkey") != "Ctrl+Alt+N" ||
            pair_store.get().at("quick_collect_hotkey") != "Ctrl+Alt+M" ||
            active_window != "Ctrl+Alt+N" || active_quick != "Ctrl+Alt+M") {
            return 19;
        }

        const auto reset_success_path = root / "hotkey-reset-success.json";
        ohmymeme::SettingsStore reset_success_store(reset_success_path);
        reset_success_store.update(
            {{"hotkey", "Ctrl+Alt+F6"},
             {"quick_collect_hotkey", "Ctrl+Alt+F7"}});
        ohmymeme::BridgeDispatcher reset_success_bridge;
        std::string reset_active_window = "Ctrl+Alt+F6";
        std::string reset_active_quick = "Ctrl+Alt+F7";
        ohmymeme::SettingsApiCallbacks reset_success_callbacks;
        reset_success_callbacks.hotkey_changed =
            [&reset_active_window](const std::string& value) {
                reset_active_window = value;
            };
        reset_success_callbacks.quick_collect_hotkey_changed =
            [&reset_active_quick](const std::string& value) {
                reset_active_quick = value;
            };
        ohmymeme::bind_settings_api(reset_success_bridge, reset_success_store,
                                    reset_success_callbacks);
        const auto reset_success =
            dispatch(reset_success_bridge, "reset_settings").at("result");
        if (reset_success.at("hotkey") != "Ctrl+Alt+N" ||
            reset_success.at("quick_collect_hotkey") != "Ctrl+Alt+M" ||
            reset_success_store.get().at("hotkey") != "Ctrl+Alt+N" ||
            reset_success_store.get().at("quick_collect_hotkey") !=
                "Ctrl+Alt+M" ||
            reset_active_window != "Ctrl+Alt+N" ||
            reset_active_quick != "Ctrl+Alt+M") {
            return 20;
        }
    }

    {
        ohmymeme::SettingsStore main_store(path);
        ohmymeme::BridgeDispatcher main_bridge;
        ohmymeme::bind_settings_api(main_bridge, main_store, {},
                                    ohmymeme::SettingsApiSurface::Main);
        const auto main_values =
            dispatch(main_bridge, "get_settings").at("result");
        if (main_values.contains("copy_resize_mode") ||
            main_values.contains("quick_collect_hotkey") ||
            main_values.contains("qqnt_auto_sync_enabled") ||
            dispatch(main_bridge, "get_current_version").at("ok")) {
            return 16;
        }
    }

    const auto stego_path = root / "legacy-stego.json";
    {
        std::ofstream output(stego_path, std::ios::binary);
        output << nlohmann::json{
            {"version", "0.2.0"},
            {"experimental_stego", true},
            {"copy_resize_enabled", false},
            {"window_width", 800},
            {"window_height", 600},
        }.dump(2);
    }
    {
        ohmymeme::SettingsStore migrated(stego_path);
        const auto values = migrated.get();
        if (values.at("copy_resize_mode") != 3 ||
            values.at("version") != std::string(ohmymeme::product::version) ||
            values.contains("window_width") || values.contains("window_height")) {
            return 10;
        }
    }

    const auto disabled_path = root / "legacy-disabled.json";
    {
        std::ofstream output(disabled_path, std::ios::binary);
        output << nlohmann::json{
            {"version", "0.2.0"},
            {"copy_resize_enabled", false},
        }.dump(2);
    }
    {
        ohmymeme::SettingsStore migrated(disabled_path);
        if (migrated.get().at("copy_resize_mode") != 0) {
            return 11;
        }
    }

    const auto explicit_path = root / "legacy-explicit.json";
    {
        std::ofstream output(explicit_path, std::ios::binary);
        output << nlohmann::json{
            {"version", "0.2.0"},
            {"copy_resize_mode", 2},
            {"experimental_stego", true},
        }.dump(2);
    }
    {
        ohmymeme::SettingsStore migrated(explicit_path);
        if (migrated.get().at("copy_resize_mode") != 2) {
            return 12;
        }
    }

    {
        const auto fixture = std::filesystem::path(TEST_FIXTURE_ROOT) /
                             "legacy-config.json";
        ohmymeme::SettingsStore migrated(fixture, "fixture-machine");
        const auto values = migrated.get();
        if (values.at("hotkey") != "Ctrl+Shift+N" ||
            values.at("grouping_mode") != "manual" ||
            values.at("ftp_password") != "native-secret" ||
            values.at("webdav_password") != "native-secret") {
            return 14;
        }
    }

    const auto same_version_path = root / "same-version-legacy.json";
    {
        const auto fixture = std::filesystem::path(TEST_FIXTURE_ROOT) /
                             "legacy-config.json";
        std::ifstream input(fixture, std::ios::binary);
        auto same_version = nlohmann::json::parse(input);
        same_version["version"] = std::string(ohmymeme::product::version);
        std::ofstream output(same_version_path, std::ios::binary);
        output << same_version.dump(2);
    }
    {
        ohmymeme::SettingsStore migrated(same_version_path, "fixture-machine");
        if (migrated.get().at("ftp_password") != "native-secret" ||
            migrated.get().at("webdav_password") != "native-secret") {
            return 21;
        }
    }

    {
        ohmymeme::SettingsStore unavailable(same_version_path,
                                             "different-machine");
        const auto values = unavailable.get();
        if (values.at("ftp_password") != "" ||
            values.at("credential_reentry_required") !=
                nlohmann::json::array({"ftp_password"})) {
            return 25;
        }
    }

    const auto damaged_path = root / "damaged-dpapi.json";
    {
        std::ofstream output(damaged_path, std::ios::binary);
        output << nlohmann::json{
            {"version", std::string(ohmymeme::product::version)},
            {"ftp_password", "dpapi:not-valid"},
            {"webdav_password", "中文密码"},
        }.dump(2);
    }
    {
        ohmymeme::SettingsStore damaged(damaged_path, "fixture-machine");
        const auto values = damaged.get();
        if (values.at("ftp_password") != "" ||
            values.at("webdav_password") != "中文密码" ||
            !values.at("credential_reentry_required").is_array() ||
            values.at("credential_reentry_required").at(0) != "ftp_password") {
            return 22;
        }
        damaged.update({{"ftp_password", "replacement-secret"}});
        auto backup_path = damaged_path;
        backup_path += ".pre-dpapi.bak";
        std::ifstream persisted_input(damaged_path, std::ios::binary);
        const auto persisted = nlohmann::json::parse(persisted_input);
        std::ifstream backup_input(backup_path, std::ios::binary);
        const auto backup = nlohmann::json::parse(backup_input);
        if (!std::filesystem::is_regular_file(backup_path) ||
            persisted.contains("credential_reentry_required") ||
            !persisted.at("ftp_password").get<std::string>().starts_with(
                "dpapi:") ||
            persisted.dump().find("replacement-secret") != std::string::npos ||
            backup.at("ftp_password") != "dpapi:not-valid") {
            return 23;
        }
        persisted_input.close();
        backup_input.close();
        const auto protected_password =
            persisted.at("ftp_password").get<std::string>();
        damaged.update({{"ftp_password", protected_password}});
        if (damaged.get().at("ftp_password") != "replacement-secret") {
            return 26;
        }
        ohmymeme::SettingsStore reloaded(damaged_path, "fixture-machine");
        if (reloaded.get().at("ftp_password") != "replacement-secret" ||
            reloaded.get().at("webdav_password") != "中文密码") {
            return 24;
        }
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
