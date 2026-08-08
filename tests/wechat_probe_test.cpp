#include "ohmymeme/wechat_probe.h"

#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include <windows.h>

int main() {
    ohmymeme::clear_diagnostic_log();
    {
        const auto picker_root = std::filesystem::temp_directory_path() /
                                 L"OhMyMemeWechatPicker";
        ohmymeme::Database picker_database(picker_root / L"memes.db");
        ohmymeme::BridgeDispatcher picker_bridge;
        ohmymeme::bind_wechat_probe_api(
            picker_bridge, picker_database, picker_root / L"cache", {},
            [picker_root] { return picker_root; });
        const auto picker_path = picker_root.u8string();
        const std::string picker_path_text(picker_path.begin(),
                                            picker_path.end());
        const auto picked = ohmymeme::BridgeDispatcher::Json::parse(
            picker_bridge.dispatch(R"({"method":"pick_wechat_directory","args":[]})"));
        if (picked.at("result").at("ok") != true ||
            picked.at("result").at("path") != picker_path_text) {
            std::cerr << picked.dump() << '\n';
            return 44;
        }
        std::error_code picker_error;
        std::filesystem::remove_all(picker_root, picker_error);
    }
    const auto ordered = ohmymeme::select_wechat_sticker_order(
        {"BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
         "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
        {{2, "cccccccccccccccccccccccccccccccc"},
         {3, "dddddddddddddddddddddddddddddddd"},
         {3, "dddddddddddddddddddddddddddddddd"}});
    if (ordered != std::vector<std::string>{
                     "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
                     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}) {
        return 35;
    }
    const auto fallback_order = ohmymeme::select_wechat_sticker_order(
        {}, {{2, "cccccccccccccccccccccccccccccccc"},
             {3, "dddddddddddddddddddddddddddddddd"},
             {3, "dddddddddddddddddddddddddddddddd"}});
    if (fallback_order !=
        std::vector<std::string>{"dddddddddddddddddddddddddddddddd"}) {
        return 36;
    }
    const auto merged = ohmymeme::merge_wechat_sticker_snapshots(
        { {"status", "supported"},
          {"source_count", 1},
          {"mapped_count", 1},
          {"files", {{{"md5", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}}} },
        { {"status", "supported"},
          {"source_count", 2},
          {"files", {{{"md5", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}}}} });
    if (merged.at("source_count") != 2 || merged.at("mapped_count") != 2 ||
        merged.at("files").size() != 2 || !merged.at("complete").get<bool>()) {
        return 37;
    }
    const auto partial_merged = ohmymeme::merge_wechat_sticker_snapshots(
        { {"status", "supported"},
          {"source_count", 18},
          {"mapped_count", 18},
          {"complete", true},
          {"files", {{{"md5", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}}} },
        { {"status", "supported"},
          {"source_count", 88},
          {"mapped_count", 3},
          {"complete", false},
          {"files", {{{"md5", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}}}} });
    if (partial_merged.at("status") != "supported" ||
        partial_merged.at("source_count") != 88 ||
        partial_merged.at("mapped_count") != 2 ||
        partial_merged.at("complete").get<bool>() ||
        partial_merged.at("files").size() != 2) {
        std::cerr << partial_merged.dump() << '\n';
        return 42;
    }
    std::vector<unsigned char> wal_database(4096, 0x11);
    std::vector<unsigned char> wal_page(4096, 0x22);
    if (!ohmymeme::apply_wechat_wal_page(wal_database, 1, wal_page) ||
        wal_database.front() != 0x22 || wal_database.back() != 0x22 ||
        ohmymeme::apply_wechat_wal_page(wal_database, 0, wal_page) ||
        ohmymeme::apply_wechat_wal_page(wal_database, 2,
                                        std::span<const unsigned char>(wal_page.data(), 8))) {
        return 32;
    }
    std::vector<unsigned char> later_page(4096, 0x33);
    if (!ohmymeme::apply_wechat_wal_page(wal_database, 1, later_page) ||
        wal_database.front() != 0x33) {
        return 33;
    }
    const std::array<unsigned char, 32> cipher_mask = {
        0xd2, 0xc7, 0x44, 0x24, 0x58, 0x02, 0x00, 0x00,
        0x00, 0x48, 0x89, 0x44, 0x24, 0x50, 0x48, 0x8b,
        0x45, 0x00, 0x48, 0x84, 0x4c, 0x24, 0x48, 0x48,
        0x89, 0x44, 0x25, 0x40, 0x48, 0x58, 0x4c, 0x24};
    const std::string raw_key =
        "x'0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        "dfea1bc685f09d53cd1aeef7f2cc2dad'";
    std::vector<unsigned char> encoded_key(raw_key.begin(), raw_key.end());
    for (std::size_t index = 0; index < encoded_key.size(); ++index) {
        encoded_key[index] ^= cipher_mask[index % cipher_mask.size()];
    }
    const auto decoded_key = ohmymeme::decode_wechat_raw_key(
        encoded_key, {cipher_mask.begin(), cipher_mask.end()});
    if (!decoded_key || decoded_key->key.size() != 32 ||
        decoded_key->salt.size() != 16 || decoded_key->salt.front() != 0xdf ||
        decoded_key->salt.back() != 0xad) {
        return 30;
    }

    const auto runtime = ohmymeme::parse_wechat_runtime_snapshot(
        "kNonStoreEmoticonTable WHERE (type == 3) AND md5 IN("
        "'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa', "
        "'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb') ORDER BY rowid ASC "
        "http://vweixinf.tc.qq.com/110/20401/stodownload?m="
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa&filekey=ok "
        "http://vweixinf.tc.qq.com/110/20401/stodownload?m="
        "cccccccccccccccccccccccccccccccc&filekey=ignored");
    if (runtime.at("status") != "supported" ||
        runtime.at("files").size() != 1 ||
        runtime.at("source_count") != 2 ||
        runtime.at("mapped_count") != 1 || runtime.at("complete") != false ||
        runtime.at("files").at(0).at("md5") !=
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") {
        std::cerr << runtime.dump() << '\n';
        return 1;
    }

    std::string separated_snapshot =
        "kNonStoreEmoticonTable schema marker\n";
    separated_snapshot.append(17000, 'x');
    separated_snapshot +=
        "\nSELECT extern_md5, encrypt_url FROM runtime statement "
        "WHERE (type == 3) AND md5 IN("
        "'dddddddddddddddddddddddddddddddd', "
        "'eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee') ORDER BY rowid ASC\n";
    separated_snapshot.append(17000, 'y');
    separated_snapshot +=
        "\nhttps://vweixinf.tc.qq.com/110/20401/stodownload?m="
        "dddddddddddddddddddddddddddddddd&filekey=separated";
    const auto separated =
        ohmymeme::parse_wechat_runtime_snapshot(separated_snapshot);
    if (separated.at("status") != "supported" ||
        separated.at("source_count") != 2 ||
        separated.at("mapped_count") != 1 || separated.at("complete") != false ||
        separated.at("files").at(0).at("md5") !=
            "dddddddddddddddddddddddddddddddd") {
        std::cerr << separated.dump() << '\n';
        return 5;
    }
    const auto url_only = ohmymeme::parse_wechat_runtime_snapshot(
        "https://vweixinf.tc.qq.com/110/20402/stodownload?m="
        "ffffffffffffffffffffffffffffffff&filekey=ok&bizid=1022");
    if (url_only.at("source_count") != 1 ||
        url_only.at("mapped_count") != 1 || !url_only.at("complete").get<bool>() ||
        url_only.at("files").at(0).at("md5") !=
            "ffffffffffffffffffffffffffffffff") {
        return 38;
    }

    const auto persist_fixture = std::filesystem::temp_directory_path() /
                                  L"OhMyMemeWechatPersistFixture";
    std::error_code persist_error;
    std::filesystem::remove_all(persist_fixture, persist_error);
    std::filesystem::create_directories(
        persist_fixture / L"business" / L"emoticon" / L"Persist" / L"aa");
    std::ofstream(persist_fixture / L"business" / L"emoticon" / L"Persist" /
                  L"aa" / L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    std::ofstream(persist_fixture / L"business" / L"emoticon" / L"Persist" /
                  L"aa" / L"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    std::ofstream(persist_fixture / L"business" / L"emoticon" / L"Persist" /
                  L"aa" / L"cccccccccccccccccccccccccccccccc");
    const auto filtered =
        ohmymeme::filter_wechat_runtime_snapshot_to_persist(
            { {"source_count", 4},
              {"files", {{{"md5", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}},
                         {{"md5", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}},
                         {{"md5", "cccccccccccccccccccccccccccccccc"}},
                         {{"md5", "dddddddddddddddddddddddddddddddd"}}}} },
            persist_fixture);
    if (filtered.at("source_count") != 3 ||
        filtered.at("mapped_count") != 3 ||
        filtered.at("files").size() != 3 ||
        filtered.at("complete") != true ||
        filtered.at("reason") != "runtime_persist_complete" ||
        filtered.at("files").at(2).at("md5") !=
            "cccccccccccccccccccccccccccccccc") {
        std::cerr << filtered.dump() << '\n';
        return 39;
    }
    std::filesystem::remove_all(persist_fixture, persist_error);

    if (!ohmymeme::wechat_runtime_version_supported("4.1.11.55") ||
        ohmymeme::wechat_runtime_version_supported("4.1.12.1")) {
        return 2;
    }
    if (!ohmymeme::wechat_runtime_generic_scan_supported("4.1.11.55") ||
        !ohmymeme::wechat_runtime_generic_scan_supported("4.1.12.1") ||
        ohmymeme::wechat_runtime_generic_scan_supported("3.9.12.17") ||
        ohmymeme::wechat_runtime_generic_scan_supported("5.0.0.1")) {
        return 40;
    }
    const auto mapping_fixture = nlohmann::json{
        {"status", "supported"},
        {"source_count", 2},
        {"mapped_count", 2},
        {"complete", true},
        {"files", {{{"md5", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}},
                   {{"md5", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}}}}};
    const auto account_mismatch = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture,
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
        false, true, true);
    const auto persist_denied = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture,
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
        true, false, true);
    const auto no_persist_match = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture, {"cccccccccccccccccccccccccccccccc"}, true, true,
        true);
    const auto partial_mapping = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture, {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}, true, true,
        true);
    const auto complete_mapping = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture,
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
        true, true, true);
    const auto generic_mapping = ohmymeme::reconcile_wechat_runtime_mapping(
        mapping_fixture,
        {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
         "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
        true, true, false);
    const auto verified_persist_mapping =
        ohmymeme::reconcile_wechat_runtime_mapping(
            {{"status", "supported"},
             {"source_count", 91},
             {"mapped_count", 26},
             {"complete", false},
             {"files",
              {{{"md5", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}},
               {{"md5", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}}}}},
            {"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
             "cccccccccccccccccccccccccccccccc"},
            true, true, true);
    if (account_mismatch.at("reason") != "wechat_account_not_in_runtime" ||
        account_mismatch.at("mapped_count") != 0 ||
        persist_denied.at("reason") != "persist_cache_access_denied" ||
        no_persist_match.at("reason") != "runtime_persist_no_match" ||
        partial_mapping.at("reason") != "runtime_persist_complete" ||
        partial_mapping.at("source_count") != 1 ||
        partial_mapping.at("mapped_count") != 1 ||
        partial_mapping.at("complete") != true ||
        complete_mapping.at("reason") != "runtime_persist_complete" ||
        complete_mapping.at("complete") != true ||
        generic_mapping.at("reason") != "runtime_persist_partial" ||
        generic_mapping.at("complete") != false ||
        verified_persist_mapping.at("source_count") != 2 ||
        verified_persist_mapping.at("mapped_count") != 2 ||
        verified_persist_mapping.at("complete") != true ||
        verified_persist_mapping.at("reason") != "runtime_persist_complete") {
        return 41;
    }

    const std::vector<unsigned char> png = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00,
        0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89,
        0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63,
        0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x89,
        0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
        0xae, 0x42, 0x60, 0x82};
    const std::string valid_md5 = "f76479ed4eae2b5bdc6f61e302ced015";
    const auto verified = ohmymeme::validate_wechat_sticker_resource(
        valid_md5,
        "https://vweixinf.tc.qq.com/110/20401/stodownload?m=" + valid_md5,
        png);
    if (verified.at("ok") != true || verified.at("extension") != ".png") {
        std::cerr << verified.dump() << '\n';
        return 3;
    }
    const auto alternate_verified = ohmymeme::validate_wechat_sticker_resource(
        valid_md5,
        "http://vweixinf.tc.qq.com/110/20402/stodownload?m=" + valid_md5,
        png);
    if (alternate_verified.at("ok") != true ||
        alternate_verified.at("extension") != ".png") {
        std::cerr << alternate_verified.dump() << '\n';
        return 34;
    }
    const auto wrong_domain = ohmymeme::validate_wechat_sticker_resource(
        valid_md5,
        "https://vweixinf.tc.qq.com.example/110/20401/stodownload?m=" +
            valid_md5,
        png);
    const auto wrong_hash = ohmymeme::validate_wechat_sticker_resource(
        "00000000000000000000000000000000",
        "https://vweixinf.tc.qq.com/110/20401/stodownload?m=" + valid_md5,
        png);
    if (wrong_domain.at("ok") != false ||
        wrong_domain.at("reason") != "url_not_allowed" ||
        wrong_hash.at("ok") != false ||
        wrong_hash.at("reason") != "resource_id_mismatch") {
        return 4;
    }

    const std::vector<unsigned char> encrypted_png = {
        0xa3, 0x2a, 0x60, 0xce, 0x95, 0xe0, 0x9a, 0x9e, 0xe0, 0x4c,
        0x7d, 0x95, 0x11, 0x52, 0x35, 0x6a, 0x39, 0x39, 0x24, 0x0e,
        0x56, 0x06, 0x43, 0xd2, 0x94, 0x60, 0x2e, 0x5e, 0x72, 0xb1,
        0x2e, 0xf3, 0x4e, 0x2a, 0x25, 0xc6, 0xaf, 0x18, 0xf4, 0x97,
        0x3b, 0x70, 0xcd, 0xe4, 0xd0, 0x99, 0xc5, 0xb1, 0x36, 0xd2,
        0x31, 0xc9, 0xd7, 0xca, 0x1f, 0xd1, 0xcc, 0x9f, 0xa7, 0x2b,
        0x98, 0x5b, 0xc9, 0xf6, 0xbf, 0xb3, 0xc0, 0x5f, 0xbf, 0x0a,
        0xeb, 0x12, 0x78, 0xa9, 0xba, 0x32, 0x86, 0x48, 0x1e, 0xd0};
    const auto decrypted_png = ohmymeme::decode_wechat_sticker_resource(
        valid_md5,
        "http://wxapp.tc.qq.com/262/20304/stodownload?m="
        "1bd28b0446f08e6c138c5b31de072778",
        "00112233445566778899aabbccddeeff", encrypted_png);
    if (!decrypted_png || *decrypted_png != png) {
        return 31;
    }

    int transient_attempts = 0;
    const auto retried_png = ohmymeme::fetch_wechat_sticker_with_retry(
        valid_md5,
        "https://vweixinf.tc.qq.com/110/20401/stodownload?m=" + valid_md5,
        "",
        [&transient_attempts, &png](std::string_view) {
            ++transient_attempts;
            return transient_attempts < 3 ? std::vector<unsigned char>{} : png;
        },
        3, std::chrono::milliseconds(0));
    if (!retried_png || *retried_png != png || transient_attempts != 3) {
        return 40;
    }

    int persistent_attempts = 0;
    const auto persistent_failure = ohmymeme::fetch_wechat_sticker_with_retry(
        valid_md5,
        "https://vweixinf.tc.qq.com/110/20401/stodownload?m=" + valid_md5,
        "",
        [&persistent_attempts](std::string_view) {
            ++persistent_attempts;
            return std::vector<unsigned char>{};
        },
        3, std::chrono::milliseconds(0));
    if (persistent_failure || persistent_attempts != 3) {
        return 41;
    }

    if (GetEnvironmentVariableW(L"OHMYMEME_WECHAT_PROBE", nullptr, 0) > 0) {
        const auto environment = ohmymeme::inspect_wechat_environment();
        std::cout << environment.dump() << '\n';
        const auto status = environment.value("status", std::string());
        return status == "supported" || status == "encrypted_index" ||
                       status == "resource_unmapped" ||
                       status == "version_unsupported"
                   ? 0
                   : 20;
    }
    wchar_t account_buffer[32768]{};
    const DWORD account_length = GetEnvironmentVariableW(
        L"OHMYMEME_WECHAT_ACCOUNT", account_buffer,
        static_cast<DWORD>(std::size(account_buffer)));
    if (account_length > 0 && account_length < std::size(account_buffer)) {
        const auto listed = ohmymeme::list_wechat_stickers(
            std::filesystem::path(account_buffer));
        std::cout << listed.dump() << '\n';
        const auto status = listed.value("status", std::string());
        return status == "supported" || status == "encrypted_index" ||
                       status == "resource_unmapped" ||
                       status == "version_unsupported"
                   ? 0
                   : 21;
    }
    wchar_t import_buffer[32768]{};
    const DWORD import_length = GetEnvironmentVariableW(
        L"OHMYMEME_WECHAT_IMPORT_ACCOUNT", import_buffer,
        static_cast<DWORD>(std::size(import_buffer)));
    if (import_length > 0 && import_length < std::size(import_buffer)) {
        const auto root = std::filesystem::temp_directory_path() /
                          (L"OhMyMemeWechatImport-" +
                           std::to_wstring(GetTickCount64()));
        std::error_code import_error;
        std::filesystem::remove_all(root, import_error);
        std::filesystem::create_directories(root, import_error);
        ohmymeme::BridgeDispatcher::Json response;
        bool passed = false;
        {
            ohmymeme::Database database(root / L"memes.db");
            response = ohmymeme::import_wechat_stickers(
                std::filesystem::path(import_buffer), database, root / L"cache");
            auto evidence = response;
            evidence["database_count"] = database.count();
            std::cout << evidence.dump() << '\n';
            const auto total = response.value("total", 0U);
            passed = response.value("status", std::string()) == "imported" &&
                     response.value("committed", false) &&
                     !response.value("rolled_back", true) && total > 0 &&
                     response.value("imported", 0U) == total &&
                     response.value("failed", 0U) == 0U &&
                     database.count() == total;
        }
        std::filesystem::remove_all(root, import_error);
        return passed ? 0 : 22;
    }
    const auto root = std::filesystem::temp_directory_path() / L"OhMyMemeWechatProbe";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    wchar_t original_profile[32768]{};
    const DWORD original_length = GetEnvironmentVariableW(
        L"USERPROFILE", original_profile,
        static_cast<DWORD>(std::size(original_profile)));
    SetEnvironmentVariableW(L"USERPROFILE", root.c_str());
    const auto missing_env = ohmymeme::inspect_wechat_environment();
    if (missing_env.at("status") != "not_found" ||
        missing_env.at("reason") != "default_root_missing" ||
        missing_env.at("root_exists") != false) {
        std::cerr << missing_env.dump() << '\n';
        return 43;
    }
    if (original_length > 0) {
        SetEnvironmentVariableW(L"USERPROFILE", original_profile);
    }
    const auto missing_logs = ohmymeme::diagnostic_log_lines();
    const auto has_missing_root_log = std::any_of(
        missing_logs.begin(), missing_logs.end(), [](const std::string& line) {
            return line.find("operation=inspect_wechat_environment") !=
                       std::string::npos &&
                   line.find("reason=default_root_missing") != std::string::npos &&
                   line.find("root_exists=false") != std::string::npos;
        });
    if (!has_missing_root_log) return 45;
    const auto account = root / L"Documents" / L"xwechat_files" / L"wxid_test";
    std::filesystem::create_directories(account / L"db_storage" / L"emoticon");
    std::filesystem::create_directories(account / L"db_storage" / L"favorite");
    std::filesystem::create_directories(account / L"business" / L"emoticon" /
                                        L"Persist" / L"aa");
    std::filesystem::create_directories(root / L"AppData" / L"Roaming" /
                                        L"Tencent" / L"xwechat");
    std::ofstream(account / L"db_storage" / L"emoticon" / L"emoticon.db",
                  std::ios::binary)
        << "encrypted-emoticon-index";
    std::ofstream(account / L"db_storage" / L"favorite" / L"favorite.db",
                  std::ios::binary)
        << "encrypted-favorite-index";
    const unsigned char decoy_png[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
        0x0d, 0x49, 0x44, 0x41, 0x54, 0x08, 0xd7, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
        0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
    std::ofstream image(account / L"business" / L"emoticon" / L"Persist" /
                            L"aa" / L"decoy.png",
                        std::ios::binary);
    image.write(reinterpret_cast<const char*>(decoy_png), sizeof(decoy_png));
    image.close();

    SetEnvironmentVariableW(L"USERPROFILE", root.c_str());
    const auto env = ohmymeme::inspect_wechat_environment();
    if (original_length > 0) {
        SetEnvironmentVariableW(L"USERPROFILE", original_profile);
    }
    if (env.at("read_only") != true || env.at("status") != "encrypted_index" ||
        env.at("accounts").size() != 1 ||
        env.at("accounts").at(0).at("id") != "wxid_test" ||
        env.at("accounts").at(0).at("status") != "encrypted_index") {
        std::cerr << env.dump() << '\n';
        return 10;
    }
    const auto files = ohmymeme::list_wechat_stickers(account);
    if (files.at("status") != "encrypted_index" ||
        !files.at("files").empty()) {
        std::cerr << files.dump() << '\n';
        return 11;
    }
    const auto logs = ohmymeme::diagnostic_log_lines();
    const auto has_probe_log = std::any_of(
        logs.begin(), logs.end(), [](const std::string& line) {
            return line.find("[wechat_probe]") != std::string::npos &&
                   line.find("operation=list_wechat_stickers") !=
                       std::string::npos &&
                   line.find("status=encrypted_index") != std::string::npos;
        });
    if (!has_probe_log) {
        return 23;
    }
    ohmymeme::Database database(root / L"memes.db");
    const auto cache = root / L"cache";
    const auto first = ohmymeme::sync_wechat_stickers(
        account, database, cache);
    if (first.at("status") != "encrypted_index" ||
        std::filesystem::exists(cache / L".wechat-sticker-sync.json") ||
        !database.collections().empty()) {
        std::cerr << first.dump() << '\n';
        return 12;
    }
    const auto unmapped = root / L"unmapped" / L"wxid_empty";
    std::filesystem::create_directories(unmapped / L"business" / L"emoticon");
    const auto missing = ohmymeme::list_wechat_stickers(unmapped);
    if (missing.at("status") != "resource_unmapped" ||
        !missing.at("files").empty()) {
        return 13;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
