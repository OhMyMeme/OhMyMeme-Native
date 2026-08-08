#include "ohmymeme/qqnt_import.h"

#include "ohmymeme/database.h"
#include "ohmymeme/settings_api.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

std::filesystem::path emoji_directory(const std::filesystem::path& root,
                                      const wchar_t* account) {
    return root / account / L"nt_qq" / L"nt_data" / L"Emoji" /
           L"personal_emoji" / L"Ori";
}

}  // namespace

int main() {
    char* refresh_probe = nullptr;
    size_t refresh_probe_size = 0;
    _dupenv_s(&refresh_probe, &refresh_probe_size,
              "OHMYMEME_QQNT_REFRESH_PROBE");
    if (refresh_probe != nullptr) {
        free(refresh_probe);
        const auto result = ohmymeme::refresh_qqnt_favorites();
        std::cout << result.dump() << '\n';
        if (result.value("status", std::string()) == "completed" ||
            result.value("resource_converged", true) ||
            !result.contains("hashes") || !result.at("hashes").is_array() ||
            !result.at("hashes").empty()) {
            return 19;
        }
        return 0;
    }
    free(refresh_probe);
    if (ohmymeme::qqnt_refresh_allows_sync(
            {{"status", "partial"}, {"resource_converged", false}}) ||
        ohmymeme::qqnt_refresh_allows_sync(
            {{"status", "completed"}, {"resource_converged", false}}) ||
        !ohmymeme::qqnt_refresh_allows_sync(
            {{"status", "completed"},
             {"resource_converged", true},
             {"hashes", nlohmann::json::array({"abc"})}})) {
        return 16;
    }
    bool malformed_refresh_rejected = false;
    try {
        malformed_refresh_rejected =
            !ohmymeme::qqnt_refresh_allows_sync(
                {{"status", "completed"},
                 {"resource_converged", "yes"},
                 {"hashes", nlohmann::json::array({"abc"})}}) &&
            !ohmymeme::qqnt_refresh_allows_sync(
                {{"status", "completed"},
                 {"resource_converged", true},
                 {"hashes", nlohmann::json::array({""})}});
    } catch (...) {
        malformed_refresh_rejected = false;
    }
    if (!malformed_refresh_rejected) {
        return 20;
    }
    nlohmann::json schedule = {
        {"qqnt_auto_sync_enabled", true},
        {"qqnt_auto_sync_accounts", {"123456"}},
        {"qqnt_auto_sync_time", "10:00"},
        {"qqnt_last_auto_sync_date", ""}};
    if (ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-04", 9, 59}) ||
        !ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-04", 10, 0}) ||
        !ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-04", 17, 30})) {
        return 10;
    }
    schedule["qqnt_last_auto_sync_date"] = "2026-08-04";
    if (ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-04", 23, 59}) ||
        !ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-05", 10, 0})) {
        return 11;
    }
    schedule["qqnt_auto_sync_time"] = "bad";
    if (ohmymeme::should_run_qqnt_daily_sync(
            schedule, {"2026-08-05", 12, 0})) {
        return 12;
    }
    nlohmann::json wechat_schedule = {
        {"wechat_auto_sync_enabled", true},
        {"wechat_auto_sync_accounts", {"wxid_a"}},
        {"qqnt_auto_sync_time", "10:00"},
        {"wechat_last_auto_sync_date", ""}};
    if (!ohmymeme::should_run_wechat_daily_sync(
            wechat_schedule, {"2026-08-04", 10, 0}) ||
        ohmymeme::should_run_wechat_daily_sync(
            wechat_schedule, {"2026-08-04", 9, 59})) {
        return 13;
    }
    wechat_schedule["wechat_last_auto_sync_date"] = "2026-08-04";
    if (ohmymeme::should_run_wechat_daily_sync(
            wechat_schedule, {"2026-08-04", 23, 59}) ||
        !ohmymeme::should_run_wechat_daily_sync(
            wechat_schedule, {"2026-08-05", 10, 0})) {
        return 14;
    }

    const std::filesystem::path fixture_root = TEST_FIXTURE_ROOT;
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-qqnt-import-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto userdata = root / "userdata";
    const auto source = emoji_directory(userdata, L"123456");
    std::filesystem::create_directories(source);
    std::filesystem::copy_file(fixture_root / "cache" / "a.png",
                               source / "favorite");
    std::ofstream(source / "unknown.dat", std::ios::binary) << "not an image";
    const auto ini = root / "UserDataInfo.ini";
    std::ofstream(ini, std::ios::binary)
        << "[UserDataSet]\nUserDataSavePath=" << userdata.string() << "\n";

    const auto environment = ohmymeme::inspect_qqnt_environment(ini);
    if (!environment.at("ok").get<bool>() ||
        environment.at("accounts").size() != 1 ||
        environment.at("accounts").at(0).at("qq") != "123456" ||
        environment.at("accounts").at(0).at("count") != 1 ||
        environment.at("accounts").at(0).at("unrecognized") != 1) {
        return 1;
    }
    bool traversal_rejected = false;
    try {
        static_cast<void>(ohmymeme::list_qqnt_emoji_files(
            "../123456", ini, userdata));
    } catch (const std::invalid_argument&) {
        traversal_rejected = true;
    }
    if (!traversal_rejected) {
        return 13;
    }
    const auto records =
        ohmymeme::list_qqnt_emoji_files("123456", ini, userdata);
    if (records.size() != 2) {
        return 2;
    }
    bool recognized = false;
    bool unrecognized = false;
    for (const auto& record : records) {
        recognized = recognized ||
                     (record.at("name") == "favorite" &&
                      record.at("extension") == ".png" &&
                      record.at("status") == "recognized");
        unrecognized = unrecognized ||
                       (record.at("name") == "unknown.dat" &&
                        record.at("status") == "unrecognized");
    }
    if (!recognized || !unrecognized ||
        !std::filesystem::exists(source / "favorite") ||
        (source / "favorite").has_extension()) {
        return 3;
    }

    const auto data = root / "native-data";
    const auto cache = data / "cache";
    std::filesystem::create_directories(cache);
    ohmymeme::Database database(data / "memes.db");
    const auto first = ohmymeme::import_qqnt_account(
        "123456", database, data, cache, ini, userdata);
    if (first.at("total") != 2 || first.at("processed") != 2 ||
        first.at("imported") != 1 || first.at("unrecognized") != 1 ||
        first.at("failed") != 0 || first.at("cancelled") != false ||
        std::filesystem::exists(data / "qqnt-import") ||
        !std::filesystem::exists(source / "favorite")) {
        return 4;
    }
    const auto collections = database.collections();
    if (collections.size() != 1 ||
        collections.at(0).at("name") != "QQ收藏 - 123456" ||
        database.count("", collections.at(0).at("id").get<long long>()) != 1) {
        return 5;
    }
    const auto repeated = ohmymeme::import_qqnt_account(
        "123456", database, data, cache, ini, userdata);
    if (repeated.at("imported") != 0 || repeated.at("duplicates") != 1 ||
        database.collections().size() != 1) {
        return 6;
    }

    const auto cancel_source = emoji_directory(userdata, L"654321");
    std::filesystem::create_directories(cancel_source);
    std::filesystem::copy_file(fixture_root / "cache" / "a.png",
                               cancel_source / "a");
    std::filesystem::copy_file(fixture_root / "cache" / "b.gif",
                               cancel_source / "b");
    int stop_checks = 0;
    const auto cancelled = ohmymeme::import_qqnt_account(
        "654321", database, data, cache, ini, userdata,
        [&stop_checks] { return ++stop_checks > 1; });
    if (cancelled.at("cancelled") != true ||
        cancelled.at("processed") != 1 ||
        std::filesystem::exists(data / "qqnt-import") ||
        !std::filesystem::exists(cancel_source / "a") ||
        !std::filesystem::exists(cancel_source / "b")) {
        return 7;
    }

    const auto log_data = root / "log-data";
    const auto log_cache = log_data / "cache";
    std::filesystem::create_directories(log_data);
    std::ofstream(log_cache, std::ios::binary) << "not a directory";
    ohmymeme::Database log_database(log_data / "memes.db");
    ohmymeme::SettingsStore log_settings(log_data / "config.json");
    log_settings.update({{"qqnt_ini_path", ini.string()},
                         {"qqnt_userdata_path", userdata.string()}});
    ohmymeme::QqntService service(log_database, log_settings, log_data,
                                  log_cache, log_data / "meme-index.json");
    if (service.start_import("not-a-number") ||
        !service.start_import("123456")) {
        return 14;
    }
    nlohmann::json state;
    for (int attempt = 0; attempt < 200; ++attempt) {
        state = service.progress();
        if (state.at("status") == "done" || state.at("status") == "error" ||
            state.at("status") == "cancelled") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (state.at("status") != "done" || state.at("failed") != 1 ||
        !state.at("log").is_array() || state.at("log").size() != 1 ||
        state.at("log").at(0).get<std::string>().find("失败: favorite") ==
            std::string::npos ||
        state.at("log").at(0).get<std::string>().find("(") ==
            std::string::npos ||
        state.at("log").at(0).get<std::string>().find(")") ==
            std::string::npos) {
        std::cerr << "QQNT failure log state: " << state.dump() << '\n';
        return 15;
    }

    const auto blocked_data = root / "blocked-sync-data";
    const auto blocked_cache = blocked_data / "cache";
    std::filesystem::create_directories(blocked_cache);
    ohmymeme::Database blocked_database(blocked_data / "memes.db");
    ohmymeme::SettingsStore blocked_settings(blocked_data / "config.json");
    blocked_settings.update({{"qqnt_ini_path", ini.string()},
                             {"qqnt_userdata_path", userdata.string()},
                             {"qqnt_last_auto_sync_date", ""}});
    ohmymeme::QqntService blocked_service(
        blocked_database, blocked_settings, blocked_data, blocked_cache,
        blocked_data / "meme-index.json", [] {
            return nlohmann::json{{"ok", false},
                                  {"status", "blocked_ui_changed"},
                                  {"resource_converged", false},
                                  {"hashes", nlohmann::json::array()}};
        });
    if (!blocked_service.start_sync({"123456"}, "daily_sync")) {
        return 17;
    }
    nlohmann::json blocked_state;
    for (int attempt = 0; attempt < 200; ++attempt) {
        blocked_state = blocked_service.progress();
        const auto status = blocked_state.value("status", std::string());
        if (status == "blocked_ui_changed" || status == "partial" ||
            status == "blocked_not_logged_in" ||
            status == "blocked_timeout" || status == "cancelled" ||
            status == "done" || status == "error") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (blocked_state.value("status", std::string()) !=
            "blocked_ui_changed" ||
        blocked_database.count() != 0 ||
        blocked_settings.get().value("qqnt_last_auto_sync_date",
                                     std::string()) != "" ||
        blocked_state.value("refresh", nlohmann::json::object())
                .value("resource_converged", true)) {
        std::cerr << "QQNT blocked sync state: " << blocked_state.dump()
                  << '\n';
        return 18;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
