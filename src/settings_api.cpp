#include "ohmymeme/settings_api.h"

#include "ohmymeme/legacy_crypto.h"
#include "ohmymeme/product_metadata.h"

#include <windows.h>
#include <wincrypt.h>

#include <array>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace ohmymeme {
namespace {

constexpr std::array<std::string_view, 6> kSecretKeys = {
    "s3_access_key",       "s3_secret_key",       "r2_access_key_id",
    "r2_secret_access_key", "ftp_password",        "webdav_password",
};

bool is_secret_key(std::string_view key) {
    for (const auto candidate : kSecretKeys) {
        if (candidate == key) {
            return true;
        }
    }
    return false;
}

bool is_runtime_extension_key(std::string_view key) {
    return key == "s3_path" || key == "qqnt_ini_path" ||
           key == "qqnt_userdata_path";
}

bool is_runtime_only_key(std::string_view key) {
    return key == "credential_reentry_required";
}

BridgeDispatcher::Json project_settings(
    const BridgeDispatcher::Json& values, SettingsApiSurface surface) {
    static constexpr std::array<std::string_view, 37> main_keys = {
        "hotkey", "auto_play_gif", "try_original_image", "grouping_mode",
        "auto_start", "silent_start", "sync_auto_fetch_index",
        "sync_auto_sync", "sync_type", "sync_delete_remote",
        "sync_remove_local", "sync_hide_upload_warning", "ftp_host",
        "ftp_port", "ftp_user", "ftp_password", "ftp_path", "s3_endpoint",
        "s3_region", "s3_bucket", "s3_access_key", "s3_secret_key",
        "s3_path", "r2_account_id", "r2_access_key_id",
        "r2_secret_access_key", "r2_bucket", "r2_path", "webdav_url",
        "webdav_user", "webdav_password", "webdav_path",
        "show_upload_progress", "show_upload_done", "show_download_progress",
        "show_download_done", "hidden_system_collections"};
    static constexpr std::array<std::string_view, 17> settings_only = {
        "copy_resize_mode", "qqnt_auto_sync_enabled",
        "qqnt_auto_sync_accounts", "qqnt_auto_sync_time",
        "qqnt_last_auto_sync_date", "quick_collect_hotkey",
        "wechat_auto_sync_enabled", "wechat_auto_sync_accounts",
        "wechat_last_auto_sync_date", "system_notifications_enabled",
        "credential_reentry_required", "smart_suggestion_enabled",
        "qq_native_suggestion_disabled",
        "wechat_native_suggestion_disabled", "suggestion_trigger_strategy",
        "suggestion_model_id",
        "suggestion_index_state"};
    BridgeDispatcher::Json result = BridgeDispatcher::Json::object();
    for (const auto key : main_keys) {
        if (values.contains(key)) {
            result[std::string(key)] = values.at(key);
        }
    }
    if (surface == SettingsApiSurface::Settings) {
        for (const auto key : settings_only) {
            if (values.contains(key)) {
                result[std::string(key)] = values.at(key);
            }
        }
    }
    return result;
}

BridgeDispatcher::Json hotkey_registration_error(std::string_view field) {
    return {{"ok", false},
            {"error", "hotkey_conflict"},
            {"field", field}};
}

bool apply_hotkey_change(const std::function<void(const std::string&)>& callback,
                         const std::string& value) {
    if (!callback) {
        return true;
    }
    try {
        callback(value);
        return true;
    } catch (...) {
        return false;
    }
}

void restore_hotkey_change(
    const std::function<void(const std::string&)>& callback,
    const std::string& value) {
    if (!callback) {
        return;
    }
    try {
        callback(value);
    } catch (...) {
    }
}

std::string base64_encode(const BYTE* data, DWORD size) {
    DWORD encoded_size = 0;
    const DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(data, size, flags, nullptr, &encoded_size)) {
        throw std::runtime_error("failed to encode protected setting");
    }
    std::string encoded(encoded_size, '\0');
    if (!CryptBinaryToStringA(data, size, flags, encoded.data(),
                              &encoded_size)) {
        throw std::runtime_error("failed to encode protected setting");
    }
    if (!encoded.empty() && encoded.back() == '\0') {
        encoded.pop_back();
    }
    return encoded;
}

std::vector<BYTE> base64_decode(std::string_view encoded) {
    DWORD decoded_size = 0;
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()),
                              CRYPT_STRING_BASE64, nullptr, &decoded_size,
                              nullptr, nullptr)) {
        throw std::runtime_error("failed to decode protected setting");
    }
    std::vector<BYTE> decoded(decoded_size);
    if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()),
                              CRYPT_STRING_BASE64, decoded.data(),
                              &decoded_size, nullptr, nullptr)) {
        throw std::runtime_error("failed to decode protected setting");
    }
    decoded.resize(decoded_size);
    return decoded;
}

bool looks_like_legacy_fernet_secret(std::string_view stored) {
    try {
        const auto decoded = base64_decode(stored);
        constexpr std::size_t salt_size = 16;
        constexpr std::string_view fernet_prefix = "gAAAA";
        if (decoded.size() < salt_size + fernet_prefix.size()) {
            return false;
        }
        const std::string_view token(
            reinterpret_cast<const char*>(decoded.data() + salt_size),
            decoded.size() - salt_size);
        return token.starts_with(fernet_prefix);
    } catch (const std::exception&) {
        return false;
    }
}

std::string protect_secret(std::string_view plain_text) {
    if (plain_text.empty()) {
        return {};
    }
    DATA_BLOB input{
        static_cast<DWORD>(plain_text.size()),
        reinterpret_cast<BYTE*>(const_cast<char*>(plain_text.data())),
    };
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"OhMyMeme Native setting", nullptr, nullptr,
                          nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw std::runtime_error("failed to protect setting with DPAPI");
    }
    try {
        const auto encoded = base64_encode(output.pbData, output.cbData);
        LocalFree(output.pbData);
        return "dpapi:" + encoded;
    } catch (...) {
        LocalFree(output.pbData);
        throw;
    }
}

std::string unprotect_secret(std::string_view protected_text) {
    constexpr std::string_view prefix = "dpapi:";
    if (!protected_text.starts_with(prefix)) {
        return std::string(protected_text);
    }
    auto encrypted = base64_decode(protected_text.substr(prefix.size()));
    DATA_BLOB input{
        static_cast<DWORD>(encrypted.size()),
        encrypted.data(),
    };
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw std::runtime_error("failed to unprotect setting with DPAPI");
    }
    std::string plain_text(reinterpret_cast<char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    return plain_text;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

std::string current_legacy_machine_id() {
    std::wstring computer_name(MAX_COMPUTERNAME_LENGTH + 1, L'\0');
    DWORD computer_name_size = static_cast<DWORD>(computer_name.size());
    if (GetComputerNameW(computer_name.data(), &computer_name_size)) {
        computer_name.resize(computer_name_size);
    } else {
        computer_name.clear();
    }

    std::wstring machine_guid(256, L'\0');
    DWORD machine_guid_size =
        static_cast<DWORD>(machine_guid.size() * sizeof(wchar_t));
    const LSTATUS result = RegGetValueW(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography",
        L"MachineGuid", RRF_RT_REG_SZ, nullptr, machine_guid.data(),
        &machine_guid_size);
    if (result == ERROR_SUCCESS && machine_guid_size >= sizeof(wchar_t)) {
        machine_guid.resize(machine_guid_size / sizeof(wchar_t));
        if (!machine_guid.empty() && machine_guid.back() == L'\0') {
            machine_guid.pop_back();
        }
    } else {
        machine_guid.clear();
    }
    return utf8(computer_name) + utf8(machine_guid);
}

}  // namespace

BridgeDispatcher::Json default_settings() {
    return {
        {"version", ""},
        {"hotkey", "Ctrl+Alt+N"},
        {"auto_start", false},
        {"silent_start", false},
        {"language", "zh-CN"},
        {"cache_max_size_mb", 500},
        {"thumbnail_size", 150},
        {"sync_auto_fetch_index", false},
        {"sync_auto_sync", false},
        {"sync_type", ""},
        {"sync_interval_minutes", 60},
        {"sync_delete_remote", false},
        {"sync_remove_local", false},
        {"sync_hide_upload_warning", false},
        {"sync_threads", 3},
        {"show_upload_progress", true},
        {"show_upload_done", true},
        {"show_download_progress", true},
        {"show_download_done", true},
        {"system_notifications_enabled", true},
        {"ftp_host", ""},
        {"ftp_port", 21},
        {"ftp_user", ""},
        {"ftp_password", ""},
        {"ftp_path", "/"},
        {"s3_endpoint", ""},
        {"s3_region", ""},
        {"s3_bucket", ""},
        {"s3_access_key", ""},
        {"s3_secret_key", ""},
        {"r2_account_id", ""},
        {"r2_access_key_id", ""},
        {"r2_secret_access_key", ""},
        {"r2_bucket", ""},
        {"r2_path", ""},
        {"webdav_url", ""},
        {"webdav_user", ""},
        {"webdav_password", ""},
        {"webdav_path", ""},
        {"webdav_timeout", 30},
        {"copy_resize_mode", 1},
        {"copy_resize_max", 200},
        {"theme", "dark"},
        {"window_x", -1},
        {"window_y", -1},
        {"auto_play_gif", true},
        {"try_original_image", false},
        {"grouping_mode", "auto"},
        {"qqnt_auto_sync_enabled", false},
        {"qqnt_auto_sync_accounts", BridgeDispatcher::Json::array()},
        {"qqnt_auto_sync_time", "10:00"},
        {"qqnt_last_auto_sync_date", ""},
        {"wechat_auto_sync_enabled", false},
        {"wechat_auto_sync_accounts", BridgeDispatcher::Json::array()},
        {"wechat_last_auto_sync_date", ""},
        {"quick_collect_hotkey", "Ctrl+Alt+M"},
        {"hidden_system_collections", BridgeDispatcher::Json::array()},
        {"smart_suggestion_enabled", false},
        {"qq_native_suggestion_disabled", false},
        {"wechat_native_suggestion_disabled", false},
        {"suggestion_trigger_strategy", "balanced"},
        {"suggestion_model_id", ""},
        {"suggestion_index_state", "not_ready"},
    };
}

SettingsStore::SettingsStore(std::filesystem::path path,
                             std::string legacy_machine_id)
    : path_(std::move(path)),
      legacy_machine_id_(std::move(legacy_machine_id)),
      values_(default_settings()) {
    load();
    if (!values_.contains("credential_reentry_required")) {
        values_["credential_reentry_required"] =
            BridgeDispatcher::Json::array();
    }
}

BridgeDispatcher::Json SettingsStore::get() const {
    std::scoped_lock lock(mutex_);
    return values_;
}

void SettingsStore::update(const BridgeDispatcher::Json& values) {
    if (!values.is_object()) {
        throw std::invalid_argument("settings must be an object");
    }
    std::scoped_lock lock(mutex_);
    for (const auto& [key, value] : values.items()) {
        if (is_secret_key(key) && value.is_string()) {
            const auto submitted = value.get<std::string>();
            values_[key] = submitted.starts_with("dpapi:")
                               ? unprotect_secret(submitted)
                               : submitted;
        } else {
            values_[key] = value;
        }
    }
    save_locked();
}

BridgeDispatcher::Json SettingsStore::reset() {
    std::scoped_lock lock(mutex_);
    values_ = default_settings();
    save_locked();
    return {
        {"hotkey", values_.at("hotkey")},
        {"quick_collect_hotkey", values_.at("quick_collect_hotkey")},
        {"auto_play_gif", values_.at("auto_play_gif")},
        {"copy_resize_mode", values_.at("copy_resize_mode")},
        {"grouping_mode", values_.at("grouping_mode")},
        {"auto_start", false},
        {"silent_start", false},
        {"sync_auto_fetch_index", false},
        {"sync_auto_sync", false},
        {"sync_type", ""},
        {"sync_delete_remote", false},
        {"sync_remove_local", false},
        {"sync_hide_upload_warning", false},
        {"ftp_host", ""},
        {"ftp_port", 21},
        {"ftp_user", ""},
        {"ftp_password", ""},
        {"ftp_path", "/"},
        {"s3_endpoint", ""},
        {"s3_region", ""},
        {"s3_bucket", ""},
        {"s3_access_key", ""},
        {"s3_secret_key", ""},
        {"s3_path", ""},
        {"r2_account_id", ""},
        {"r2_access_key_id", ""},
        {"r2_secret_access_key", ""},
        {"r2_bucket", ""},
        {"r2_path", ""},
        {"webdav_url", ""},
        {"webdav_user", ""},
        {"webdav_password", ""},
        {"webdav_path", ""},
        {"show_upload_progress", true},
        {"show_upload_done", true},
        {"show_download_progress", true},
        {"show_download_done", true},
        {"system_notifications_enabled", true},
        {"smart_suggestion_enabled", false},
        {"qq_native_suggestion_disabled", false},
        {"wechat_native_suggestion_disabled", false},
        {"suggestion_trigger_strategy", "balanced"},
        {"suggestion_model_id", ""},
        {"suggestion_index_state", "not_ready"},
    };
}

void SettingsStore::load() {
    std::ifstream input(path_, std::ios::binary);
    if (!input) {
        return;
    }
    try {
        auto loaded = BridgeDispatcher::Json::parse(input);
        if (!loaded.is_object()) {
            return;
        }
        const bool is_legacy_config =
            loaded.value("version", std::string()) != product::version;
        for (const auto& [key, value] : loaded.items()) {
            if (!is_runtime_only_key(key) &&
                (values_.contains(key) || is_runtime_extension_key(key))) {
                values_[key] = value;
            }
        }
        auto reentry_required = BridgeDispatcher::Json::array();
        for (const auto key : kSecretKeys) {
            auto& value = values_[std::string(key)];
            if (value.is_string()) {
                const auto stored = value.get<std::string>();
                if (stored.starts_with("dpapi:")) {
                    try {
                        value = unprotect_secret(stored);
                    } catch (const std::exception&) {
                        value = "";
                        reentry_required.push_back(key);
                        backup_required_ = true;
                    }
                } else if (!stored.empty()) {
                    if (legacy_machine_id_.empty()) {
                        legacy_machine_id_ = current_legacy_machine_id();
                    }
                    const auto legacy =
                        decrypt_legacy_secret(stored, legacy_machine_id_);
                    if (!legacy.empty()) {
                        value = legacy;
                    } else if (looks_like_legacy_fernet_secret(stored)) {
                        value = "";
                        reentry_required.push_back(key);
                    } else {
                        value = stored;
                    }
                    backup_required_ = true;
                }
            }
        }
        values_["credential_reentry_required"] =
            std::move(reentry_required);
        if (is_legacy_config) {
            if (!loaded.contains("copy_resize_mode")) {
                if (loaded.value("experimental_stego", false)) {
                    values_["copy_resize_mode"] = 3;
                } else if (loaded.contains("copy_resize_enabled") &&
                           loaded.at("copy_resize_enabled").is_boolean() &&
                           !loaded.at("copy_resize_enabled").get<bool>()) {
                    values_["copy_resize_mode"] = 0;
                }
            }
            values_["version"] = product::version;
            backup_required_ = true;
        }
    } catch (const BridgeDispatcher::Json::exception&) {
    }
}

void SettingsStore::save_locked() {
    std::error_code error;
    std::filesystem::create_directories(path_.parent_path(), error);
    if (error) {
        throw std::runtime_error("failed to create settings directory");
    }
    if (backup_required_ && std::filesystem::is_regular_file(path_)) {
        auto backup_path = path_;
        backup_path += L".pre-dpapi.bak";
        std::filesystem::copy_file(path_, backup_path,
                                   std::filesystem::copy_options::skip_existing,
                                   error);
        if (error) {
            throw std::runtime_error("failed to back up settings file");
        }
    }
    auto temporary_path = path_;
    temporary_path += L".tmp";
    std::ofstream output(temporary_path,
                         std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("failed to open settings file");
    }
    auto persisted = values_;
    persisted.erase("credential_reentry_required");
    for (auto& [key, value] : persisted.items()) {
        if (is_secret_key(key) && value.is_string()) {
            auto plain_text = value.get<std::string>();
            if (plain_text.starts_with("dpapi:")) {
                plain_text = unprotect_secret(plain_text);
            }
            value = protect_secret(plain_text);
        }
    }
    output << persisted.dump(2);
    output.flush();
    const auto write_failed = !output;
    output.close();
    if (write_failed || output.fail()) {
        std::filesystem::remove(temporary_path, error);
        throw std::runtime_error("failed to write settings file");
    }
    if (!MoveFileExW(temporary_path.c_str(), path_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary_path, error);
        throw std::runtime_error("failed to replace settings file");
    }
    backup_required_ = false;
}

void bind_settings_api(BridgeDispatcher& bridge, SettingsStore& store) {
    bind_settings_api(bridge, store, {}, SettingsApiSurface::Settings);
}

void bind_settings_api(BridgeDispatcher& bridge, SettingsStore& store,
                       const SettingsApiCallbacks& callbacks,
                       SettingsApiSurface surface) {
    bridge.bind("get_settings",
                [&store, callbacks, surface](const BridgeDispatcher::Json& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "get_settings takes no arguments");
                    }
                    auto values = store.get();
                    if (callbacks.get_auto_start) {
                        values["auto_start"] = callbacks.get_auto_start();
                    }
                    return project_settings(values, surface);
                });
    bridge.bind("save_settings", [&store, callbacks](const BridgeDispatcher::Json& args) {
        if (args.size() != 1 || !args.at(0).is_object()) {
            throw std::invalid_argument("save_settings requires one object");
        }
        const auto previous = store.get();
        auto merged = previous;
        for (const auto& [key, value] : args.at(0).items()) {
            merged[key] = value;
        }
        const auto previous_hotkey =
            previous.value("hotkey", std::string("Ctrl+Alt+N"));
        const auto previous_quick = previous.value(
            "quick_collect_hotkey", std::string("Ctrl+Alt+M"));
        const auto next_hotkey =
            merged.value("hotkey", std::string("Ctrl+Alt+N"));
        const auto next_quick = merged.value(
            "quick_collect_hotkey", std::string("Ctrl+Alt+M"));
        const bool change_hotkey = callbacks.hotkey_changed &&
                                   next_hotkey != previous_hotkey;
        const bool change_quick = callbacks.quick_collect_hotkey_changed &&
                                  next_quick != previous_quick;
        const auto strategy = merged.value(
            "suggestion_trigger_strategy", std::string("balanced"));
        if (strategy != "conservative" && strategy != "balanced" &&
            strategy != "aggressive") {
            return BridgeDispatcher::Json{
                {"ok", false},
                {"error", "invalid_suggestion_trigger_strategy"}};
        }
        if (merged.value("smart_suggestion_enabled", false) &&
            !merged.value("qq_native_suggestion_disabled", false) &&
            !merged.value("wechat_native_suggestion_disabled", false)) {
            return BridgeDispatcher::Json{
                {"ok", false},
                {"error", "native_suggestion_confirmation_required"}};
        }
        bool hotkey_applied = false;
        bool quick_applied = false;
        if (change_hotkey) {
            if (!apply_hotkey_change(callbacks.hotkey_changed, next_hotkey)) {
                return hotkey_registration_error("hotkey");
            }
            hotkey_applied = true;
        }
        if (change_quick) {
            if (!apply_hotkey_change(callbacks.quick_collect_hotkey_changed,
                                     next_quick)) {
                if (hotkey_applied) {
                    restore_hotkey_change(callbacks.hotkey_changed,
                                          previous_hotkey);
                }
                return hotkey_registration_error("quick_collect_hotkey");
            }
            quick_applied = true;
        }
        try {
            if (callbacks.set_auto_start &&
                (args.at(0).contains("auto_start") ||
                 args.at(0).contains("silent_start"))) {
                callbacks.set_auto_start(merged.value("auto_start", false),
                                         merged.value("silent_start", false));
            }
            auto persisted = args.at(0);
            if (merged.value("qqnt_auto_sync_enabled", false) &&
                merged.value("qqnt_auto_sync_accounts", nlohmann::json::array())
                    .empty()) {
                persisted["qqnt_auto_sync_enabled"] = false;
            }
            if (merged.value("wechat_auto_sync_enabled", false) &&
                merged.value("wechat_auto_sync_accounts", nlohmann::json::array())
                    .empty()) {
                persisted["wechat_auto_sync_enabled"] = false;
            }
            store.update(persisted);
        } catch (...) {
            if (quick_applied) {
                restore_hotkey_change(callbacks.quick_collect_hotkey_changed,
                                      previous_quick);
            }
            if (hotkey_applied) {
                restore_hotkey_change(callbacks.hotkey_changed, previous_hotkey);
            }
            throw;
        }
        if (callbacks.refresh_main) {
            callbacks.refresh_main();
        }
        if (callbacks.suggestion_settings_changed &&
            (args.at(0).contains("smart_suggestion_enabled") ||
             args.at(0).contains("qq_native_suggestion_disabled") ||
             args.at(0).contains("wechat_native_suggestion_disabled") ||
             args.at(0).contains("suggestion_trigger_strategy"))) {
            const bool enabled =
                merged.value("smart_suggestion_enabled", false);
            const bool newly_enabled =
                enabled && !previous.value("smart_suggestion_enabled", false);
            callbacks.suggestion_settings_changed(enabled, newly_enabled);
        }
        return BridgeDispatcher::Json(nullptr);
    });
    if (surface == SettingsApiSurface::Settings) {
        bridge.bind("delete_suggestion_model",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "delete_suggestion_model takes no arguments");
                        }
                        return callbacks.delete_suggestion_model
                                   ? callbacks.delete_suggestion_model()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
        bridge.bind("rebuild_suggestion_index",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "rebuild_suggestion_index takes no arguments");
                        }
                        return callbacks.rebuild_suggestion_index
                                   ? callbacks.rebuild_suggestion_index()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
        bridge.bind("get_suggestion_model_progress",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "get_suggestion_model_progress takes no arguments");
                        }
                        return callbacks.get_suggestion_model_progress
                                   ? callbacks.get_suggestion_model_progress()
                                   : BridgeDispatcher::Json{
                                         {"status", "not_ready"},
                                         {"bytes_done", 0},
                                         {"bytes_total", 0}};
                    });
        bridge.bind("cancel_suggestion_model_download",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "cancel_suggestion_model_download takes no arguments");
                        }
                        return callbacks.cancel_suggestion_model_download
                                   ? callbacks.cancel_suggestion_model_download()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
        bridge.bind("stop_suggestion_index_build",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "stop_suggestion_index_build takes no arguments");
                        }
                        return callbacks.stop_suggestion_index_build
                                   ? callbacks.stop_suggestion_index_build()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
        bridge.bind("recheck_suggestion_build_resources",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "recheck_suggestion_build_resources takes no arguments");
                        }
                        return callbacks.recheck_suggestion_build_resources
                                   ? callbacks.recheck_suggestion_build_resources()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
        bridge.bind("release_suggestion_model_memory",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty()) {
                            throw std::invalid_argument(
                                "release_suggestion_model_memory takes no arguments");
                        }
                        return callbacks.release_suggestion_model_memory
                                   ? callbacks.release_suggestion_model_memory()
                                   : BridgeDispatcher::Json{
                                         {"ok", false},
                                         {"error", "model_not_ready"}};
                    });
    }
    bridge.bind("reset_settings", [&store, callbacks](const BridgeDispatcher::Json& args) {
        if (!args.empty()) {
            throw std::invalid_argument("reset_settings takes no arguments");
        }
        const auto previous = store.get();
        const auto defaults = default_settings();
        const auto previous_hotkey =
            previous.value("hotkey", std::string("Ctrl+Alt+N"));
        const auto previous_quick = previous.value(
            "quick_collect_hotkey", std::string("Ctrl+Alt+M"));
        const auto default_hotkey =
            defaults.at("hotkey").get<std::string>();
        const auto default_quick =
            defaults.at("quick_collect_hotkey").get<std::string>();
        const bool change_hotkey = callbacks.hotkey_changed &&
                                   default_hotkey != previous_hotkey;
        const bool change_quick = callbacks.quick_collect_hotkey_changed &&
                                  default_quick != previous_quick;
        bool hotkey_applied = false;
        bool quick_applied = false;
        if (change_hotkey) {
            if (!apply_hotkey_change(callbacks.hotkey_changed, default_hotkey)) {
                return hotkey_registration_error("hotkey");
            }
            hotkey_applied = true;
        }
        if (change_quick) {
            if (!apply_hotkey_change(callbacks.quick_collect_hotkey_changed,
                                     default_quick)) {
                if (hotkey_applied) {
                    restore_hotkey_change(callbacks.hotkey_changed,
                                          previous_hotkey);
                }
                return hotkey_registration_error("quick_collect_hotkey");
            }
            quick_applied = true;
        }
        BridgeDispatcher::Json result;
        try {
            if (callbacks.set_auto_start) {
                callbacks.set_auto_start(false, false);
            }
            if (callbacks.reset_collection_visibility) {
                callbacks.reset_collection_visibility();
            }
            result = store.reset();
        } catch (...) {
            if (quick_applied) {
                restore_hotkey_change(callbacks.quick_collect_hotkey_changed,
                                      previous_quick);
            }
            if (hotkey_applied) {
                restore_hotkey_change(callbacks.hotkey_changed, previous_hotkey);
            }
            throw;
        }
        if (callbacks.refresh_main) {
            callbacks.refresh_main();
        }
        if (callbacks.suggestion_settings_changed) {
            const bool enabled =
                result.value("smart_suggestion_enabled", false);
            const bool newly_enabled =
                enabled && !previous.value("smart_suggestion_enabled", false);
            callbacks.suggestion_settings_changed(enabled, newly_enabled);
        }
        return result;
    });
    if (surface == SettingsApiSurface::Settings) {
        bridge.bind("get_hidden_collections",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (!args.empty() || !callbacks.get_hidden_collections) {
                            throw std::invalid_argument(
                                "get_hidden_collections is unavailable");
                        }
                        return callbacks.get_hidden_collections();
                    });
        bridge.bind("set_collection_hidden",
                    [callbacks](const BridgeDispatcher::Json& args) {
                        if (args.size() != 2 ||
                            !callbacks.set_collection_hidden) {
                            throw std::invalid_argument(
                                "set_collection_hidden is unavailable");
                        }
                        const auto result = callbacks.set_collection_hidden(
                            args.at(0).get<long long>(), args.at(1).get<bool>());
                        if (result.value("ok", false) && callbacks.refresh_main) {
                            callbacks.refresh_main();
                        }
                        return result;
                    });
        bridge.bind("get_current_version", [](const BridgeDispatcher::Json& args) {
            if (!args.empty()) {
                throw std::invalid_argument(
                    "get_current_version takes no arguments");
            }
            return BridgeDispatcher::Json(product::version);
        });
    }
}

}  // namespace ohmymeme
