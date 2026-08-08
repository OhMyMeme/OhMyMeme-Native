#include "ohmymeme/qqnt_import.h"

// Ported from QQFavoriteExtract 1.4.3 behavior by VanillaNahida.
// This module is distributed under GNU GPL-3.0 with the rest of OhMyMeme.

#include "ohmymeme/database.h"
#include "ohmymeme/bridge_dispatcher.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/settings_api.h"

#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace ohmymeme {
namespace {

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
        nullptr, nullptr);
    if (size <= 0) {
        throw std::runtime_error("failed to encode QQNT path");
    }
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) {
        throw std::runtime_error("failed to decode QQNT path");
    }
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::string path_utf8(const std::filesystem::path& path) {
    return wide_to_utf8(path.wstring());
}

std::optional<std::wstring> decode_multibyte(
    const std::vector<unsigned char>& bytes, UINT code_page, DWORD flags) {
    if (bytes.empty()) {
        return std::wstring();
    }
    const auto size = MultiByteToWideChar(
        code_page, flags, reinterpret_cast<const char*>(bytes.data()),
        static_cast<int>(bytes.size()), nullptr, 0);
    if (size <= 0) {
        return std::nullopt;
    }
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (MultiByteToWideChar(
            code_page, flags, reinterpret_cast<const char*>(bytes.data()),
            static_cast<int>(bytes.size()), result.data(), size) <= 0) {
        return std::nullopt;
    }
    if (!result.empty() && result.front() == 0xfeff) {
        result.erase(result.begin());
    }
    return result;
}

std::optional<std::wstring> decode_utf16(
    const std::vector<unsigned char>& bytes) {
    if (bytes.size() < 2 || bytes.size() % 2 != 0) {
        return std::nullopt;
    }
    const bool little = bytes[0] == 0xff && bytes[1] == 0xfe;
    const bool big = bytes[0] == 0xfe && bytes[1] == 0xff;
    if (!little && !big) {
        return std::nullopt;
    }
    std::wstring result;
    result.reserve(bytes.size() / 2 - 1);
    for (size_t index = 2; index + 1 < bytes.size(); index += 2) {
        const auto value = little
                               ? static_cast<unsigned short>(
                                     bytes[index] | (bytes[index + 1] << 8))
                               : static_cast<unsigned short>(
                                     (bytes[index] << 8) | bytes[index + 1]);
        result.push_back(static_cast<wchar_t>(value));
    }
    return result;
}

bool valid_ini_content(const std::wstring& content) {
    if (content.find(L"[UserDataSet]") == std::wstring::npos) {
        return false;
    }
    const bool has_chinese = std::any_of(
        content.begin(), content.end(),
        [](wchar_t value) { return value >= 0x4e00 && value <= 0x9fff; });
    const bool all_ascii = std::all_of(
        content.begin(), content.end(),
        [](wchar_t value) { return value >= 0 && value < 128; });
    return has_chinese || all_ascii;
}

std::optional<std::wstring> read_qqnt_ini(
    const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    const std::vector<unsigned char> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::vector<std::optional<std::wstring>> candidates;
    candidates.push_back(decode_multibyte(bytes, CP_UTF8,
                                          MB_ERR_INVALID_CHARS));
    candidates.push_back(decode_utf16(bytes));
    for (const auto code_page : {54936U, 936U, 950U, 28591U, 20127U}) {
        candidates.push_back(decode_multibyte(bytes, code_page, 0));
    }
    for (auto& candidate : candidates) {
        if (candidate && valid_ini_content(*candidate)) {
            return std::move(candidate);
        }
    }
    return std::nullopt;
}

std::wstring trim(std::wstring value) {
    const auto whitespace = [](wchar_t item) {
        return std::iswspace(static_cast<wint_t>(item)) != 0;
    };
    while (!value.empty() && whitespace(value.front())) {
        value.erase(value.begin());
    }
    while (!value.empty() && whitespace(value.back())) {
        value.pop_back();
    }
    return value;
}

std::wstring lowercase(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t item) {
                       return static_cast<wchar_t>(
                           std::towlower(static_cast<wint_t>(item)));
                   });
    return value;
}

std::filesystem::path userdata_from_ini(
    const std::filesystem::path& ini_path) {
    const auto content = read_qqnt_ini(ini_path);
    if (!content) {
        return {};
    }
    std::wistringstream lines(*content);
    std::wstring line;
    bool in_section = false;
    while (std::getline(lines, line)) {
        line = trim(std::move(line));
        if (line.empty() || line.front() == L';' || line.front() == L'#') {
            continue;
        }
        if (line.front() == L'[' && line.back() == L']') {
            in_section = lowercase(line) == L"[userdataset]";
            continue;
        }
        if (!in_section) {
            continue;
        }
        const auto separator = line.find_first_of(L"=:");
        if (separator == std::wstring::npos ||
            lowercase(trim(line.substr(0, separator))) !=
                L"userdatasavepath") {
            continue;
        }
        return std::filesystem::path(trim(line.substr(separator + 1)));
    }
    return {};
}

std::filesystem::path resolve_userdata(
    const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path) {
    return userdata_save_path.empty() ? userdata_from_ini(ini_path)
                                      : userdata_save_path;
}

std::filesystem::path emoji_directory(
    const std::filesystem::path& userdata_save_path,
    const std::string& qq_number) {
    return userdata_save_path / utf8_to_wide(qq_number) / L"nt_qq" /
           L"nt_data" / L"Emoji" / L"personal_emoji" / L"Ori";
}

bool numeric_name(const std::filesystem::path& path) {
    const auto name = path.filename().wstring();
    return !name.empty() &&
           std::all_of(name.begin(), name.end(), [](wchar_t item) {
               return item >= L'0' && item <= L'9';
           });
}

bool numeric_account(std::string_view value) {
    return !value.empty() &&
           std::all_of(value.begin(), value.end(), [](char item) {
               return item >= '0' && item <= '9';
           });
}

bool path_is_within(const std::filesystem::path& root,
                    const std::filesystem::path& path) {
    std::error_code error;
    const auto canonical_root = std::filesystem::weakly_canonical(root, error);
    if (error) {
        return false;
    }
    const auto canonical_path = std::filesystem::weakly_canonical(path, error);
    if (error) {
        return false;
    }
    const auto relative = canonical_path.lexically_relative(canonical_root);
    if (relative.empty() || relative.is_absolute()) {
        return false;
    }
    return std::none_of(relative.begin(), relative.end(), [](const auto& part) {
        return part == L"..";
    });
}

std::vector<std::filesystem::path> sorted_files(
    const std::filesystem::path& root) {
    std::vector<std::filesystem::path> files;
    std::error_code error;
    std::filesystem::recursive_directory_iterator iterator(
        root, std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        if (iterator->is_regular_file(error) && !error) {
            files.push_back(iterator->path());
        }
        iterator.increment(error);
        if (error) {
            error.clear();
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string random_directory_name() {
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        throw std::runtime_error("failed to create QQNT staging ID");
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto value : bytes) {
        output << std::setw(2) << static_cast<int>(value);
    }
    return output.str();
}

struct StagingCleanup {
    std::filesystem::path directory;
    std::filesystem::path parent;

    ~StagingCleanup() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        error.clear();
        std::filesystem::remove(parent, error);
    }
};

void increment(nlohmann::json& value, const char* key) {
    value[key] = value.value(key, 0) + 1;
}

}  // namespace

std::filesystem::path default_qqnt_ini_path() {
    return L"C:\\Users\\Public\\Documents\\Tencent\\QQ\\UserDataInfo.ini";
}

nlohmann::json refresh_qqnt_favorites() {
    nlohmann::json result = {{"ok", false},
                             {"status", "blocked_ui_changed"},
                             {"reason", "ui_selector_not_confirmed"},
                             {"opened", false},
                             {"scrolled", 0},
                             {"refresh_rounds", 0},
                             {"resource_converged", false},
                             {"hashes", nlohmann::json::array()}};
    struct ForegroundRestore {
        HWND window = nullptr;

        ~ForegroundRestore() {
            if (window && IsWindow(window) && GetForegroundWindow() != window) {
                SetForegroundWindow(window);
            }
        }
    } restore{GetForegroundWindow()};
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool owned = com == S_OK || com == S_FALSE;
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return result;
    Microsoft::WRL::ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&automation)))) {
        if (owned) CoUninitialize();
        result["reason"] = "ui_automation_unavailable";
        return result;
    }
    struct VisibleQqWindow {
        DWORD pid = 0;
    } visible;
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            if (!IsWindowVisible(window) || GetWindowTextLengthW(window) <= 0) {
                return TRUE;
            }
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid == 0) return TRUE;
            const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                             FALSE, pid);
            if (!process) return TRUE;
            std::array<wchar_t, 32768> path{};
            DWORD size = static_cast<DWORD>(path.size());
            const bool matched =
                QueryFullProcessImageNameW(process, 0, path.data(), &size) &&
                _wcsicmp(std::filesystem::path(path.data()).filename().c_str(),
                         L"QQ.exe") == 0;
            CloseHandle(process);
            if (!matched) return TRUE;
            auto* state = reinterpret_cast<VisibleQqWindow*>(parameter);
            state->pid = pid;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&visible));
    DWORD qq_pid = visible.pid;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (qq_pid == 0 && snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{sizeof(entry)};
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, L"QQ.exe") == 0) {
                    qq_pid = entry.th32ProcessID;
                    break;
                }
            } while (Process32NextW(snapshot, &entry));
        }
    }
    if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
    if (qq_pid == 0) {
        if (owned) CoUninitialize();
        result["status"] = "blocked_not_logged_in";
        result["reason"] = "qq_not_running";
        return result;
    }
    if (visible.pid == 0) {
        if (owned) CoUninitialize();
        result["status"] = "blocked_not_logged_in";
        result["reason"] = "qq_window_not_available";
        return result;
    }
    Microsoft::WRL::ComPtr<IUIAutomationElement> root;
    if (FAILED(automation->GetRootElement(&root))) {
        if (owned) CoUninitialize();
        return result;
    }
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_I4;
    value.lVal = static_cast<LONG>(qq_pid);
    Microsoft::WRL::ComPtr<IUIAutomationCondition> condition;
    const auto condition_result = automation->CreatePropertyCondition(
        UIA_ProcessIdPropertyId, value, &condition);
    VariantClear(&value);
    if (FAILED(condition_result)) {
        if (owned) CoUninitialize();
        return result;
    }
    Microsoft::WRL::ComPtr<IUIAutomationElementArray> elements;
    if (FAILED(root->FindAll(TreeScope_Descendants, condition.Get(),
                             &elements)) || !elements) {
        if (owned) CoUninitialize();
        return result;
    }
    int element_count = 0;
    elements->get_Length(&element_count);
    for (int i = 0; i < element_count; ++i) {
        Microsoft::WRL::ComPtr<IUIAutomationElement> element;
        if (FAILED(elements->GetElement(i, &element)) || !element) continue;
        BSTR raw_name = nullptr;
        if (FAILED(element->get_CurrentName(&raw_name)) || !raw_name) continue;
        const std::wstring name(raw_name, SysStringLen(raw_name));
        SysFreeString(raw_name);
        if (name.find(L"收藏") != std::wstring::npos ||
            name.find(L"表情") != std::wstring::npos) {
            Microsoft::WRL::ComPtr<IInvokeProvider> invoke;
            if (SUCCEEDED(element->GetCurrentPatternAs(
                    UIA_InvokePatternId, IID_PPV_ARGS(&invoke))) && invoke) {
                if (SUCCEEDED(invoke->Invoke())) {
                    result["opened"] = true;
                }
            }
        }
    }
    if (result["opened"].get<bool>()) {
        result["status"] = "partial";
        result["reason"] = "resource_convergence_unverified";
    }
    if (owned) CoUninitialize();
    return result;
}

bool qqnt_refresh_allows_sync(const nlohmann::json& refresh_result) {
    if (!refresh_result.is_object()) return false;
    const auto status = refresh_result.find("status");
    const auto converged = refresh_result.find("resource_converged");
    const auto hashes = refresh_result.find("hashes");
    if (status == refresh_result.end() || !status->is_string() ||
        status->get<std::string>() != "completed" ||
        converged == refresh_result.end() || !converged->is_boolean() ||
        !converged->get<bool>() || hashes == refresh_result.end() ||
        !hashes->is_array() || hashes->empty()) {
        return false;
    }
    return std::all_of(hashes->begin(), hashes->end(), [](const auto& hash) {
        return hash.is_string() && !hash.get_ref<const std::string&>().empty();
    });
}

nlohmann::json list_qqnt_emoji_files(
    const std::string& qq_number, const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path) {
    if (!numeric_account(qq_number)) {
        throw std::invalid_argument("QQ 账号必须为纯数字");
    }
    const auto userdata = resolve_userdata(ini_path, userdata_save_path);
    if (userdata.empty()) {
        throw std::runtime_error(
            "无法从配置文件获取用户数据保存路径: " + path_utf8(ini_path));
    }
    const auto source = emoji_directory(userdata, qq_number);
    if (!path_is_within(userdata, source)) {
        throw std::invalid_argument("QQ 表情缓存目录超出用户数据目录");
    }
    if (!std::filesystem::is_directory(source)) {
        throw std::runtime_error("未找到该账号的表情缓存目录: " +
                                 path_utf8(source));
    }
    auto records = nlohmann::json::array();
    for (const auto& path : sorted_files(source)) {
        const auto info = probe_image(path);
        records.push_back(
            {{"qq", qq_number},
             {"path", path_utf8(path)},
             {"name", path_utf8(path.filename())},
             {"extension", info.valid ? info.extension : ""},
             {"status", info.valid ? "recognized" : "unrecognized"},
             {"reason", info.valid ? "" : "unsupported_file_type"}});
    }
    return records;
}

nlohmann::json inspect_qqnt_environment(
    const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path) {
    const auto userdata = resolve_userdata(ini_path, userdata_save_path);
    if (userdata.empty()) {
        return {{"ok", false},
                {"error", "config"},
                {"message", "无法读取配置文件或缺少 UserDataSavePath: " +
                                path_utf8(ini_path)},
                {"userdata_save_path", ""},
                {"accounts", nlohmann::json::array()}};
    }
    if (!std::filesystem::is_directory(userdata)) {
        return {{"ok", false},
                {"error", "path_missing"},
                {"message", "用户数据目录不存在: " + path_utf8(userdata)},
                {"userdata_save_path", path_utf8(userdata)},
                {"accounts", nlohmann::json::array()}};
    }
    std::vector<std::filesystem::path> account_paths;
    std::error_code error;
    for (std::filesystem::directory_iterator iterator(userdata, error), end;
         !error && iterator != end; iterator.increment(error)) {
        if (iterator->is_directory(error) && !error &&
            numeric_name(iterator->path()) &&
            std::filesystem::is_directory(emoji_directory(
                userdata, path_utf8(iterator->path().filename())))) {
            account_paths.push_back(iterator->path());
        }
    }
    std::sort(account_paths.begin(), account_paths.end());
    auto accounts = nlohmann::json::array();
    for (const auto& account_path : account_paths) {
        const auto qq = path_utf8(account_path.filename());
        const auto records = list_qqnt_emoji_files(qq, ini_path, userdata);
        size_t recognized = 0;
        for (const auto& record : records) {
            recognized += record.at("status") == "recognized" ? 1 : 0;
        }
        accounts.push_back(
            {{"qq", qq},
             {"nickname", ""},
             {"count", recognized},
             {"unrecognized", records.size() - recognized}});
    }
    return {{"ok", true},
            {"error", ""},
            {"message", ""},
            {"userdata_save_path", path_utf8(userdata)},
            {"accounts", std::move(accounts)}};
}

nlohmann::json import_qqnt_account(
    const std::string& qq_number, Database& database,
    const std::filesystem::path& data_directory,
    const std::filesystem::path& cache_directory,
    const std::filesystem::path& ini_path,
    const std::filesystem::path& userdata_save_path,
    QqntStopCallback should_stop, QqntProgressCallback on_progress) {
    const auto records =
        list_qqnt_emoji_files(qq_number, ini_path, userdata_save_path);
    const auto staging_parent = data_directory / L"qqnt-import";
    const auto staging = staging_parent / utf8_to_wide(random_directory_name());
    std::filesystem::create_directories(staging);
    StagingCleanup cleanup{staging, staging_parent};
    nlohmann::json result = {
        {"total", records.size()},
        {"processed", 0},
        {"imported", 0},
        {"duplicates", 0},
        {"failed", 0},
        {"unrecognized", 0},
        {"cancelled", false},
        {"meme_ids", nlohmann::json::array()},
        {"items", nlohmann::json::array()},
        {"collection", "QQ收藏 - " + qq_number},
    };
    std::optional<long long> collection_id;
    for (const auto& record : records) {
        if (record.at("status") == "recognized") {
            collection_id = database.get_or_create_source_collection(
                result.at("collection").get<std::string>(), "qqnt_source",
                "qqnt:" + qq_number);
            break;
        }
    }
    size_t index = 0;
    for (const auto& record : records) {
        if (should_stop && should_stop()) {
            result["cancelled"] = true;
            break;
        }
        nlohmann::json item = {{"path", record.at("path")},
                               {"meme_id", nullptr}};
        if (record.at("status") != "recognized") {
            increment(result, "processed");
            increment(result, "unrecognized");
            item["status"] = "unrecognized";
        } else {
            try {
                std::wostringstream filename;
                filename << std::setw(6) << std::setfill(L'0') << index
                         << utf8_to_wide(
                                record.at("extension").get<std::string>());
                const auto staged = staging / filename.str();
                std::filesystem::copy_file(
                    std::filesystem::path(utf8_to_wide(
                        record.at("path").get<std::string>())),
                    staged);
                const auto imported = import_meme_files(
                    database, cache_directory,
                    {{staged, record.at("name").get<std::string>()}},
                    collection_id);
                increment(result, "processed");
                result["imported"] = result.at("imported").get<size_t>() +
                                     imported.at("imported").get<size_t>();
                result["duplicates"] =
                    result.at("duplicates").get<size_t>() +
                    imported.at("duplicates").get<size_t>();
                result["failed"] = result.at("failed").get<size_t>() +
                                   imported.at("failed").get<size_t>();
                for (const auto& id : imported.at("ids")) {
                    result["meme_ids"].push_back(id);
                    item["meme_id"] = id;
                }
                item["status"] = imported.at("imported").get<int>() > 0
                                     ? "imported"
                                 : imported.at("duplicates").get<int>() > 0
                                     ? "duplicate"
                                     : "failed";
                if (item.at("status") == "failed") {
                    item["error"] = "导入文件失败";
                }
            } catch (const std::exception& error) {
                increment(result, "processed");
                increment(result, "failed");
                item["status"] = "failed";
                item["error"] = error.what();
            }
        }
        result["items"].push_back(std::move(item));
        ++index;
        if (on_progress) {
            on_progress(result, record);
        }
    }
    return result;
}

bool should_run_qqnt_daily_sync(const nlohmann::json& settings,
                                const QqntLocalTime& now) {
    if (!settings.value("qqnt_auto_sync_enabled", false)) {
        return false;
    }
    const auto accounts = settings.value(
        "qqnt_auto_sync_accounts", std::vector<std::string>());
    if (accounts.empty() ||
        settings.value("qqnt_last_auto_sync_date", std::string()) ==
            now.date) {
        return false;
    }
    const auto configured =
        settings.value("qqnt_auto_sync_time", std::string("10:00"));
    if (configured.size() != 5 || configured.at(2) != ':' ||
        !std::isdigit(static_cast<unsigned char>(configured.at(0))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(1))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(3))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(4)))) {
        return false;
    }
    const auto hour = std::stoi(configured.substr(0, 2));
    const auto minute = std::stoi(configured.substr(3, 2));
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }
    return now.hour > hour || (now.hour == hour && now.minute >= minute);
}

bool should_run_wechat_daily_sync(const nlohmann::json& settings,
                                  const QqntLocalTime& now) {
    if (!settings.value("wechat_auto_sync_enabled", false)) {
        return false;
    }
    const auto accounts = settings.value(
        "wechat_auto_sync_accounts", std::vector<std::string>());
    if (accounts.empty() ||
        settings.value("wechat_last_auto_sync_date", std::string()) ==
            now.date) {
        return false;
    }
    const auto configured =
        settings.value("qqnt_auto_sync_time", std::string("10:00"));
    if (configured.size() != 5 || configured.at(2) != ':' ||
        !std::isdigit(static_cast<unsigned char>(configured.at(0))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(1))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(3))) ||
        !std::isdigit(static_cast<unsigned char>(configured.at(4)))) {
        return false;
    }
    const auto hour = std::stoi(configured.substr(0, 2));
    const auto minute = std::stoi(configured.substr(3, 2));
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }
    return now.hour > hour || (now.hour == hour && now.minute >= minute);
}

QqntLocalTime current_qqnt_local_time() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &time);
    std::ostringstream date;
    date << std::put_time(&local, "%Y-%m-%d");
    return {date.str(), local.tm_hour, local.tm_min};
}

QqntService::QqntService(Database& database, SettingsStore& settings,
                         std::filesystem::path data_directory,
                         std::filesystem::path cache_directory,
                         std::filesystem::path manifest_path)
    : QqntService(database, settings, std::move(data_directory),
                  std::move(cache_directory), std::move(manifest_path),
                  refresh_qqnt_favorites) {}

QqntService::QqntService(Database& database, SettingsStore& settings,
                         std::filesystem::path data_directory,
                         std::filesystem::path cache_directory,
                         std::filesystem::path manifest_path,
                         QqntRefreshCallback refresh_favorites)
    : database_(database),
      settings_(settings),
      data_directory_(std::move(data_directory)),
      cache_directory_(std::move(cache_directory)),
      manifest_path_(std::move(manifest_path)),
      state_({{"status", "idle"},
              {"task_type", ""},
              {"progress", 0},
              {"message", ""},
              {"error", ""},
              {"log", nlohmann::json::array()},
              {"result", nullptr},
              {"total", 0},
              {"processed", 0},
              {"imported", 0},
              {"duplicates", 0},
               {"failed", 0},
               {"unrecognized", 0},
               {"current_file", ""}}),
      refresh_favorites_(std::move(refresh_favorites)) {}

QqntService::~QqntService() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::pair<std::filesystem::path, std::filesystem::path>
QqntService::configured_paths() const {
    const auto values = settings_.get();
    const auto ini_value = values.value("qqnt_ini_path", std::string());
    const auto userdata_value =
        values.value("qqnt_userdata_path", std::string());
    const auto ini = ini_value.empty()
                         ? default_qqnt_ini_path()
                         : std::filesystem::path(utf8_to_wide(ini_value));
    const auto userdata = userdata_value.empty()
                              ? std::filesystem::path()
                              : std::filesystem::path(
                                    utf8_to_wide(userdata_value));
    return {ini, userdata};
}

nlohmann::json QqntService::inspect_environment() const {
    const auto [ini, userdata] = configured_paths();
    return inspect_qqnt_environment(ini, userdata);
}

void QqntService::update_state(const nlohmann::json& values) {
    std::scoped_lock lock(state_mutex_);
    for (const auto& [key, value] : values.items()) {
        state_[key] = value;
    }
}

void QqntService::append_log(const std::string& message) {
    std::scoped_lock lock(state_mutex_);
    if (!state_["log"].is_array()) {
        state_["log"] = nlohmann::json::array();
    }
    state_["log"].push_back(message);
    while (state_["log"].size() > 100) {
        state_["log"].erase(state_["log"].begin());
    }
}

void QqntService::finish_error(const std::string& error) {
    update_state({{"status", "error"},
                  {"message", "导入失败"},
                  {"error", error},
                  {"current_file", ""}});
}

bool QqntService::begin_task(const std::string& task_type,
                             const std::function<void()>& worker) {
    {
        std::scoped_lock lock(state_mutex_);
        if (state_.value("status", std::string()) == "running" ||
            state_.value("status", std::string()) == "starting") {
            return false;
        }
        state_["status"] = "starting";
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    cancel_requested_ = false;
    update_state({{"status", "running"},
                  {"task_type", task_type},
                  {"progress", 0},
                  {"message", task_type == "direct_import" ? "准备中"
                                                             : "准备同步"},
                  {"error", ""},
                  {"log", nlohmann::json::array()},
                  {"result", nullptr},
                  {"total", 0},
                  {"processed", 0},
                  {"imported", 0},
                  {"duplicates", 0},
                  {"failed", 0},
                  {"unrecognized", 0},
                  {"current_file", ""}});
    try {
        worker_ = std::jthread([this, worker] {
            try {
                worker();
            } catch (const std::exception& error) {
                finish_error(error.what());
            } catch (...) {
                finish_error("unknown QQNT error");
            }
        });
    } catch (...) {
        finish_error("failed to start QQNT worker");
        return false;
    }
    return true;
}

bool QqntService::start_import(const std::string& qq_number) {
    if (!numeric_account(qq_number)) {
        return false;
    }
    return begin_task("direct_import", [this, qq_number] {
        const auto [ini, userdata] = configured_paths();
        const auto result = import_qqnt_account(
            qq_number, database_, data_directory_, cache_directory_, ini,
            userdata, [this] { return cancel_requested_.load(); },
            [this](const auto& current, const auto& record) {
                const auto total = current.value("total", 0);
                const auto processed = current.value("processed", 0);
                const auto progress =
                    total > 0 ? processed * 100 / total : 100;
                const auto source = std::filesystem::path(utf8_to_wide(
                    record.value("path", std::string())));
                update_state(
                    {{"progress", progress},
                     {"message", "导入中 " + std::to_string(processed) +
                                     "/" + std::to_string(total)},
                     {"total", total},
                     {"processed", processed},
                     {"imported", current.value("imported", 0)},
                     {"duplicates", current.value("duplicates", 0)},
                     {"failed", current.value("failed", 0)},
                     {"unrecognized", current.value("unrecognized", 0)},
                     {"current_file", path_utf8(source.filename())}});
                const auto& items = current.at("items");
                if (!items.empty() &&
                    items.back().value("status", std::string()) == "failed") {
                    const auto& item = items.back();
                    append_log("失败: " + path_utf8(source.filename()) +
                               " (" + item.value("error", std::string()) +
                               ")");
                }
            });
        if (result.value("imported", 0) > 0) {
            build_manifest(database_, cache_directory_, manifest_path_);
        }
        const bool cancelled = result.value("cancelled", false);
        const auto total = result.value("total", 0);
        const auto processed = result.value("processed", 0);
        update_state(
            {{"status", cancelled ? "cancelled" : "done"},
             {"progress", total > 0 ? processed * 100 / total : 100},
             {"message", cancelled ? "已取消" : "导入完成"},
             {"result", result},
             {"total", total},
             {"processed", processed},
             {"imported", result.value("imported", 0)},
             {"duplicates", result.value("duplicates", 0)},
             {"failed", result.value("failed", 0)},
             {"unrecognized", result.value("unrecognized", 0)},
             {"current_file", ""}});
        std::function<void()> refresh;
        {
            std::scoped_lock lock(state_mutex_);
            refresh = refresh_callback_;
        }
        if (refresh) {
            refresh();
        }
    });
}

bool QqntService::start_sync(const std::vector<std::string>& accounts,
                             const std::string& task_type) {
    if (accounts.empty()) {
        return false;
    }
    return begin_task(task_type, [this, accounts, task_type] {
        update_state({{"message", "Refreshing QQ favorites"}});
        const auto qq_refresh = refresh_favorites_();
        if (cancel_requested_) {
            update_state({{"status", "cancelled"},
                          {"progress", 100},
                          {"message", "Cancelled"},
                          {"refresh", qq_refresh}});
            return;
        }
        if (!qqnt_refresh_allows_sync(qq_refresh)) {
            auto status = qq_refresh.value("status", std::string());
            const bool known_status =
                status == "partial" || status == "blocked_not_logged_in" ||
                status == "blocked_ui_changed" ||
                status == "blocked_timeout" || status == "cancelled";
            if (!known_status) {
                status = "blocked_ui_changed";
            }
            update_state({{"status", status},
                          {"progress", 100},
                          {"message", "QQ refresh did not converge"},
                          {"refresh", qq_refresh},
                          {"result", nullptr}});
            return;
        }
        nlohmann::json aggregate = {
            {"accounts_total", accounts.size()},
            {"accounts_done", 0},
            {"failed_accounts", 0},
            {"total", 0},
            {"processed", 0},
            {"imported", 0},
            {"duplicates", 0},
            {"failed", 0},
            {"unrecognized", 0},
            {"cancelled", false},
            {"account_results", nlohmann::json::array()},
            {"refresh", qq_refresh}};
        const auto [ini, userdata] = configured_paths();
        for (const auto& account : accounts) {
            if (cancel_requested_) {
                aggregate["cancelled"] = true;
                break;
            }
            nlohmann::json entry = {{"qq", account},
                                    {"result", nullptr},
                                    {"error", ""}};
            try {
                const auto result = import_qqnt_account(
                    account, database_, data_directory_, cache_directory_, ini,
                    userdata,
                    [this] { return cancel_requested_.load(); });
                entry["result"] = result;
                for (const auto* key : {"total", "processed", "imported",
                                        "duplicates", "failed",
                                        "unrecognized"}) {
                    aggregate[key] = aggregate.value(key, 0) +
                                     result.value(key, 0);
                }
                if (result.value("cancelled", false)) {
                    aggregate["cancelled"] = true;
                }
            } catch (const std::exception& error) {
                aggregate["failed_accounts"] =
                    aggregate.value("failed_accounts", 0) + 1;
                entry["error"] = error.what();
            }
            aggregate["accounts_done"] =
                aggregate.value("accounts_done", 0) + 1;
            aggregate["processed"] = aggregate.value("processed", 0);
            aggregate["account_results"].push_back(std::move(entry));
            const auto done = aggregate.value("accounts_done", 0);
            update_state(
                {{"progress", done * 100 /
                                  aggregate.value("accounts_total", 1)},
                 {"message", "正在同步 QQ " + account},
                 {"imported", aggregate.value("imported", 0)},
                 {"duplicates", aggregate.value("duplicates", 0)},
                 {"failed", aggregate.value("failed", 0)},
                 {"unrecognized", aggregate.value("unrecognized", 0)}});
            if (aggregate.value("cancelled", false)) {
                break;
            }
        }
        if (aggregate.value("imported", 0) > 0) {
            build_manifest(database_, cache_directory_, manifest_path_);
        }
        if (task_type == "daily_sync" &&
            !aggregate.value("cancelled", false) &&
            aggregate.value("failed_accounts", 0) == 0) {
            const auto now = std::chrono::system_clock::now();
            const auto time = std::chrono::system_clock::to_time_t(now);
            std::tm local{};
            localtime_s(&local, &time);
            std::ostringstream date;
            date << std::put_time(&local, "%Y-%m-%d");
            settings_.update({{"qqnt_last_auto_sync_date", date.str()}});
        }
        const bool cancelled = aggregate.value("cancelled", false);
        update_state({{"status", cancelled ? "cancelled" : "done"},
                      {"progress", 100},
                      {"message", cancelled ? "已取消" : "同步完成"},
                      {"result", aggregate},
                      {"total", aggregate.value("total", 0)},
                      {"processed", aggregate.value("processed", 0)},
                      {"imported", aggregate.value("imported", 0)},
                      {"duplicates", aggregate.value("duplicates", 0)},
                      {"failed", aggregate.value("failed", 0)},
                      {"unrecognized",
                       aggregate.value("unrecognized", 0)}});
        std::function<void()> refresh;
        {
            std::scoped_lock lock(state_mutex_);
            refresh = refresh_callback_;
        }
        if (refresh && !cancelled) {
            refresh();
        }
    });
}

nlohmann::json QqntService::progress() const {
    std::scoped_lock lock(state_mutex_);
    return state_;
}

void QqntService::cancel() { cancel_requested_ = true; }

void QqntService::set_refresh_callback(std::function<void()> callback) {
    std::scoped_lock lock(state_mutex_);
    refresh_callback_ = std::move(callback);
}

void bind_qqnt_api(BridgeDispatcher& bridge, QqntService& service,
                   SettingsStore& settings,
                   const QqntApiCallbacks& callbacks) {
    bridge.bind("qqnt_check_env", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("qqnt_check_env expects no arguments");
        }
        return service.inspect_environment();
    });
    bridge.bind("qqnt_refresh", [](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("qqnt_refresh expects no arguments");
        }
        return refresh_qqnt_favorites();
    });
    bridge.bind("qqnt_pick_ini",
                [&service, &settings, callbacks](const auto& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "qqnt_pick_ini expects no arguments");
                    }
                    if (!callbacks.pick_ini) {
                        return nlohmann::json{{"ok", false}};
                    }
                    const auto path = callbacks.pick_ini();
                    if (!path) {
                        return nlohmann::json{{"ok", false},
                                              {"cancelled", true}};
                    }
                    settings.update({{"qqnt_ini_path", path_utf8(*path)},
                                     {"qqnt_userdata_path", ""}});
                    return service.inspect_environment();
                });
    bridge.bind("qqnt_pick_userdata",
                [&service, &settings, callbacks](const auto& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "qqnt_pick_userdata expects no arguments");
                    }
                    if (!callbacks.pick_userdata) {
                        return nlohmann::json{{"ok", false}};
                    }
                    const auto path = callbacks.pick_userdata();
                    if (!path) {
                        return nlohmann::json{{"ok", false},
                                              {"cancelled", true}};
                    }
                    settings.update(
                        {{"qqnt_userdata_path", path_utf8(*path)}});
                    return service.inspect_environment();
                });
    bridge.bind("qqnt_start", [&service](const auto& args) {
        if (args.size() != 1 || !args.at(0).is_string()) {
            throw std::invalid_argument("qqnt_start expects one account");
        }
        const bool started =
            service.start_import(args.at(0).template get<std::string>());
        return nlohmann::json{
            {"ok", started},
            {"error", started ? "" : "已有导入任务正在运行"}};
    });
    bridge.bind("qqnt_get_progress", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument(
                "qqnt_get_progress expects no arguments");
        }
        return service.progress();
    });
    bridge.bind("qqnt_cancel", [&service](const auto& args) {
        if (!args.empty()) {
            throw std::invalid_argument("qqnt_cancel expects no arguments");
        }
        service.cancel();
        return nlohmann::json(nullptr);
    });
}

}  // namespace ohmymeme
