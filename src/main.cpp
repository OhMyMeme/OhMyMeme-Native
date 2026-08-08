#include "ohmymeme/adb_import.h"
#include "ohmymeme/application_api.h"
#include "ohmymeme/async_bridge.h"
#include "ohmymeme/bridge_script.h"
#include "ohmymeme/clipboard_output.h"
#include "ohmymeme/data_api.h"
#include "ohmymeme/database.h"
#include "ohmymeme/external_drag.h"
#include "ohmymeme/loopback_http_server.h"
#include "ohmymeme/input_api.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/platform_util.h"
#include "ohmymeme/qqnt_import.h"
#include "ohmymeme/runtime_paths.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/migration.h"
#include "ohmymeme/navigation_policy.h"
#include "ohmymeme/network_api.h"
#include "ohmymeme/settings_api.h"
#include "ohmymeme/shell_integration.h"
#include "ohmymeme/sync_service.h"
#include "ohmymeme/update_service.h"
#include "ohmymeme/window_api.h"
#include "ohmymeme/wechat_probe.h"
#include "ohmymeme/window_spec.h"

#include <WebView2.h>
#include <wrl.h>

#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <mutex>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClass[] = L"OhMyMemeNativeWindow";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kRefreshDataMessage = WM_APP + 2;
constexpr UINT kBridgeResponseMessage = WM_APP + 3;
constexpr UINT_PTR kQqntSchedulerTimer = 2001;
constexpr UINT kTrayShow = 1001;
constexpr UINT kTraySettings = 1002;
constexpr UINT kTrayExit = 1003;
constexpr int kWindowHotkey = 1;
constexpr int kQuickCollectHotkey = 2;
constexpr int kAppIcon = 101;
constexpr UINT kShutdownForUpdateMessage = WM_APP + 100;

struct WindowContext {
    HWND window = nullptr;
    bool is_main = false;
    bool resizable = false;
    std::wstring route;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    ohmymeme::BridgeDispatcher bridge;
    std::unique_ptr<ohmymeme::AsyncBridgeDispatcher> async_bridge;
};

HINSTANCE application_instance = nullptr;
HANDLE singleton_mutex = nullptr;
bool shutdown_requested = false;
bool hidden_smoke = false;
bool silent_start = false;
bool tray_added = false;
NOTIFYICONDATAW tray_icon{};
std::optional<ohmymeme::HotkeySpec> window_hotkey;
std::optional<ohmymeme::HotkeySpec> quick_collect_hotkey;
std::unique_ptr<ohmymeme::LoopbackHttpServer> http_server;
std::unique_ptr<ohmymeme::SettingsStore> settings_store;
std::unique_ptr<ohmymeme::Database> database;
std::unique_ptr<ohmymeme::UpdateService> update_service;
std::unique_ptr<ohmymeme::SyncService> sync_service;

ohmymeme::ImportOptions current_import_options() {
    const auto values = settings_store ? settings_store->get()
                                        : nlohmann::json::object();
    const auto megabytes = values.value("cache_max_size_mb", 500LL);
    return {megabytes > 0
                ? static_cast<std::uint64_t>(megabytes) * 1024ULL * 1024ULL
                : 0};
}
std::unique_ptr<ohmymeme::QqntService> qqnt_service;
std::unique_ptr<ohmymeme::AdbImportService> adb_import_service;
ohmymeme::DataApiPaths data_api_paths;
std::filesystem::path webview_data_path;
std::string wechat_daily_attempt_date;
std::thread wechat_daily_thread;
std::atomic_bool wechat_daily_running = false;
std::mutex wechat_daily_mutex;
std::unique_ptr<WindowContext> main_context;
std::unique_ptr<WindowContext> settings_context;
HICON application_icon_big = nullptr;
HICON application_icon_small = nullptr;

std::optional<std::filesystem::path> shutdown_target_from_command_line() {
    int count = 0;
    LPWSTR* values = CommandLineToArgvW(GetCommandLineW(), &count);
    if (values == nullptr) {
        return std::nullopt;
    }
    std::optional<std::filesystem::path> result;
    for (int index = 1; index + 1 < count; ++index) {
        if (_wcsicmp(values[index], L"--shutdown-for-update") == 0) {
            result = std::filesystem::path(values[index + 1]);
            break;
        }
    }
    LocalFree(values);
    return result;
}

struct ShutdownSearch {
    std::filesystem::path target;
    std::vector<HWND> windows;
    DWORD process_id = 0;
};

BOOL CALLBACK collect_shutdown_windows(HWND window, LPARAM parameter) {
    auto& search = *reinterpret_cast<ShutdownSearch*>(parameter);
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name,
                      static_cast<int>(std::size(class_name))) == 0 ||
        _wcsicmp(class_name, kWindowClass) != 0) {
        return TRUE;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION |
                                           SYNCHRONIZE,
                                       FALSE, process_id);
    if (process == nullptr) {
        return TRUE;
    }
    std::wstring executable(32768, L'\0');
    DWORD length = static_cast<DWORD>(executable.size());
    const bool queried = QueryFullProcessImageNameW(
                             process, 0, executable.data(), &length) != FALSE;
    CloseHandle(process);
    if (!queried) {
        return TRUE;
    }
    executable.resize(length);
    if (_wcsicmp(std::filesystem::path(executable).lexically_normal().c_str(),
                 search.target.lexically_normal().c_str()) != 0) {
        return TRUE;
    }
    search.windows.push_back(window);
    search.process_id = process_id;
    return TRUE;
}

bool wait_for_process_exit(DWORD process_id, DWORD timeout_ms) {
    const HANDLE process =
        OpenProcess(SYNCHRONIZE, FALSE, process_id);
    if (process == nullptr) {
        return true;
    }
    const DWORD result = WaitForSingleObject(process, timeout_ms);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
}

int request_shutdown_for_executable(const std::filesystem::path& target) {
    ShutdownSearch search{std::filesystem::absolute(target), {}, 0};
    EnumWindows(collect_shutdown_windows,
                reinterpret_cast<LPARAM>(&search));
    if (search.windows.empty() || search.process_id == 0) {
        return 0;
    }
    for (const auto window : search.windows) {
        SendMessageTimeoutW(window, kShutdownForUpdateMessage, 0, 0,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, nullptr);
    }
    if (wait_for_process_exit(search.process_id, 5000)) {
        return 0;
    }
    for (const auto window : search.windows) {
        SendMessageTimeoutW(window, WM_COMMAND, MAKEWPARAM(kTrayExit, 0), 0,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, nullptr);
    }
    return wait_for_process_exit(search.process_id, 10000) ? 0 : 5;
}

void establish_process_dpi_awareness() {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        return;
    }
    using SetContext = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set_context = reinterpret_cast<SetContext>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context != nullptr) {
        SetLastError(ERROR_SUCCESS);
        if (set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) ||
            GetLastError() == ERROR_ACCESS_DENIED) {
            return;
        }
    }
    using SetLegacy = BOOL(WINAPI*)();
    const auto set_legacy = reinterpret_cast<SetLegacy>(
        GetProcAddress(user32, "SetProcessDPIAware"));
    if (set_legacy != nullptr) {
        set_legacy();
    }
}

HICON load_application_icon(int width, int height) {
    return reinterpret_cast<HICON>(LoadImageW(
        application_instance, MAKEINTRESOURCEW(kAppIcon), IMAGE_ICON, width,
        height, LR_SHARED));
}

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}

std::string narrow(std::wstring_view text) {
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

std::filesystem::path executable_directory() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                            static_cast<DWORD>(path.size()));
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path settings_path() {
    if (hidden_smoke) {
        return std::filesystem::temp_directory_path() /
               L"OhMyMemeNativeHiddenSmoke" / L"config.json";
    }
    std::wstring app_data(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        L"APPDATA", app_data.data(), static_cast<DWORD>(app_data.size()));
    if (length > 0 && length < app_data.size()) {
        app_data.resize(length);
        return std::filesystem::path(app_data) / L"OhMyMemeNative" /
               L"config.json";
    }
    return executable_directory() / L"data" / L"config.json";
}

std::filesystem::path environment_root(const wchar_t* name);

std::filesystem::path data_path() {
    if (hidden_smoke) {
        return std::filesystem::temp_directory_path() /
               L"OhMyMemeNativeHiddenSmoke" / L"data";
    }
    std::wstring local_data(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local_data.data(),
        static_cast<DWORD>(local_data.size()));
    if (length > 0 && length < local_data.size()) {
        local_data.resize(length);
        const auto default_root = std::filesystem::path(local_data) /
                                  L"OhMyMemeNative";
        const auto roaming = environment_root(L"APPDATA");
        if (roaming.empty()) {
            return default_root;
        }
        return ohmymeme::resolve_data_root(
            roaming / L"OhMyMemeNative" / L"data-root.txt", default_root);
    }
    return executable_directory() / L"data";
}

std::filesystem::path environment_root(const wchar_t* name) {
    std::wstring value(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        name, value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 || length >= value.size()) {
        return {};
    }
    value.resize(length);
    return value;
}

bool run_first_migration(const std::filesystem::path& runtime_data,
                         const std::filesystem::path& runtime_settings) {
    if (hidden_smoke) {
        return true;
    }
    const auto roaming = environment_root(L"APPDATA");
    const auto local = environment_root(L"LOCALAPPDATA");
    if (roaming.empty() || local.empty()) {
        return true;
    }
    ohmymeme::MigrationOptions options{
        .source_data = local / L"OhMyMeme",
        .source_config = roaming / L"OhMyMeme" / L"config.json",
        .destination_data = runtime_data,
        .destination_config = runtime_settings,
        .legacy_machine_id = {},
        .source_app_running = ohmymeme::legacy_app_running,
    };
    if (!ohmymeme::legacy_migration_available(options)) {
        return true;
    }
    if (silent_start) {
        return false;
    }
    const int choice = MessageBoxW(
        nullptr,
        L"检测到旧版 OhMyMeme 数据。是否复制表情、分组和设置到 "
        L"OhMyMeme Native？\n\n迁移只会读取并复制旧数据，不会修改旧版。",
        L"OhMyMeme Native 数据迁移",
        MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
    if (choice == IDCANCEL) {
        return false;
    }
    if (choice == IDNO) {
        return true;
    }
    const auto result = ohmymeme::migrate_legacy_data(options, true);
    const auto status = result.value("status", std::string());
    if (status == "complete" || status == "already_migrated") {
        return true;
    }
    if (status == "source_app_running") {
        MessageBoxW(nullptr, L"请先退出旧版 OhMyMeme，再重新启动迁移。",
                    L"OhMyMeme Native 数据迁移",
                    MB_OK | MB_ICONWARNING);
        return false;
    }
    const auto detail = widen(result.value("error", std::string()));
    const auto message =
        L"迁移未完成，Native 数据尚未启用。请修复问题后重试。\n\n" +
        detail;
    MessageBoxW(nullptr, message.c_str(), L"OhMyMeme Native 数据迁移",
                MB_OK | MB_ICONERROR);
    return false;
}

void resize_webview(WindowContext& context) {
    if (!context.controller || context.window == nullptr) {
        return;
    }
    RECT bounds{};
    GetClientRect(context.window, &bounds);
    context.controller->put_Bounds(bounds);
}

void apply_window_shape(HWND window) {
    RECT bounds{};
    if (!GetClientRect(window, &bounds)) {
        return;
    }
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) {
        return;
    }
    int diameter = MulDiv(20, static_cast<int>(GetDpiForWindow(window)), 96);
    if (diameter < 16) {
        diameter = 16;
    }
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter,
                                     diameter);
    if (region != nullptr && SetWindowRgn(window, region, TRUE) == 0) {
        DeleteObject(region);
    }
    const DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &preference,
                          sizeof(preference));
}

void report_error(HWND window, const wchar_t* message) {
    if (hidden_smoke) {
        OutputDebugStringW(message);
        OutputDebugStringW(L"\n");
        return;
    }
    MessageBoxW(window, message, L"OhMyMeme Native", MB_OK | MB_ICONERROR);
}

void move_window(HWND window, int dx, int dy) {
    RECT bounds{};
    if (!GetWindowRect(window, &bounds)) {
        return;
    }
    SetWindowPos(window, nullptr, bounds.left + dx, bounds.top + dy, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
}

void show_settings_window();

void show_main_window() {
    if (!main_context || main_context->window == nullptr) {
        return;
    }
    ShowWindow(main_context->window, SW_SHOWNORMAL);
    UpdateWindow(main_context->window);
    SetForegroundWindow(main_context->window);
    if (main_context->webview) {
        main_context->webview->ExecuteScript(L"refreshForWindowShow();", nullptr);
    }
}

void toggle_main_window() {
    if (!main_context || main_context->window == nullptr) {
        return;
    }
    if (IsWindowVisible(main_context->window)) {
        ShowWindow(main_context->window, SW_HIDE);
    } else {
        show_main_window();
    }
}

void notify_user(const wchar_t* title, const wchar_t* message,
                 DWORD icon = NIIF_INFO) {
    if (!tray_added ||
        (settings_store &&
         !settings_store->get().value("system_notifications_enabled", true))) {
        return;
    }
    tray_icon.uFlags = NIF_INFO;
    wcsncpy_s(tray_icon.szInfoTitle, title, _TRUNCATE);
    wcsncpy_s(tray_icon.szInfo, message, _TRUNCATE);
    tray_icon.dwInfoFlags = icon;
    Shell_NotifyIconW(NIM_MODIFY, &tray_icon);
}

bool apply_hotkey(int identifier, const std::string& value,
                  std::optional<ohmymeme::HotkeySpec>& current) {
    const auto next = ohmymeme::parse_hotkey(value);
    if (!next || !main_context || main_context->window == nullptr) {
        return false;
    }
    UnregisterHotKey(main_context->window, identifier);
    if (RegisterHotKey(main_context->window, identifier, next->modifiers,
                       next->virtual_key)) {
        current = next;
        return true;
    }
    if (current) {
        RegisterHotKey(main_context->window, identifier, current->modifiers,
                       current->virtual_key);
    }
    return false;
}

void run_quick_collect() {
    if (!main_context || !database) {
        return;
    }
    const auto paths = ohmymeme::clipboard_image_files(
        reinterpret_cast<std::uintptr_t>(main_context->window));
    if (paths.empty()) {
        notify_user(L"OhMyMeme Native", L"剪贴板中没有可识别的图片。",
                    NIIF_WARNING);
        return;
    }
    std::vector<ohmymeme::ImportRecord> records;
    records.reserve(paths.size());
    for (const auto& path : paths) {
        records.push_back({path, path.filename().string()});
    }
    const auto collection = database->get_or_create_source_collection(
        "快捷收藏", "quick_collect_source", "quick_collect");
    const auto result = ohmymeme::import_meme_files_with_limits(
        *database, data_api_paths.cache, records, collection,
        current_import_options());
    ohmymeme::cleanup_clipboard_image_files();
    const auto imported = result.at("imported").get<long long>();
    const auto duplicates = result.at("duplicates").get<long long>();
    if (imported > 0 || duplicates > 0) {
        ohmymeme::build_manifest(*database, data_api_paths.cache,
                                 data_api_paths.manifest);
        PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
        if (imported > 0) {
            const auto message = L"已加入快捷收藏：" +
                                 std::to_wstring(imported) + L" 张。";
            notify_user(L"快捷收藏", message.c_str());
        }
    } else {
        notify_user(L"快捷收藏", L"图片导入失败。", NIIF_ERROR);
    }
}

void add_tray_icon() {
    if (hidden_smoke || !main_context || main_context->window == nullptr) {
        return;
    }
    tray_icon = {};
    tray_icon.cbSize = sizeof(tray_icon);
    tray_icon.hWnd = main_context->window;
    tray_icon.uID = 1;
    tray_icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray_icon.uCallbackMessage = kTrayMessage;
    tray_icon.hIcon = LoadIconW(application_instance,
                                MAKEINTRESOURCEW(kAppIcon));
    wcsncpy_s(tray_icon.szTip, L"OhMyMeme Native", _TRUNCATE);
    tray_added = Shell_NotifyIconW(NIM_ADD, &tray_icon) != FALSE;
}

void remove_shell_integrations() {
    if (main_context && main_context->window != nullptr) {
        UnregisterHotKey(main_context->window, kWindowHotkey);
        UnregisterHotKey(main_context->window, kQuickCollectHotkey);
    }
    window_hotkey.reset();
    quick_collect_hotkey.reset();
    if (tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &tray_icon);
        tray_added = false;
    }
}

void show_tray_menu() {
    if (!main_context || main_context->window == nullptr) {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kTrayShow, L"显示主窗口");
    AppendMenuW(menu, MF_STRING, kTraySettings, L"设置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayExit, L"退出");
    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(main_context->window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                   cursor.x, cursor.y, 0, main_context->window, nullptr);
    DestroyMenu(menu);
}

std::optional<std::filesystem::path> select_qqnt_ini(HWND owner) {
    std::vector<wchar_t> buffer(32768, L'\0');
    constexpr wchar_t filter[] =
        L"INI Files (*.ini)\0*.ini\0All Files (*)\0*\0\0";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) {
        return std::nullopt;
    }
    return std::filesystem::path(buffer.data());
}

std::optional<std::filesystem::path> select_qqnt_userdata(HWND owner) {
    BROWSEINFOW dialog{};
    dialog.hwndOwner = owner;
    dialog.lpszTitle = L"选择 QQ 用户数据目录";
    dialog.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE item = SHBrowseForFolderW(&dialog);
    if (item == nullptr) {
        return std::nullopt;
    }
    std::wstring path(32768, L'\0');
    const bool resolved = SHGetPathFromIDListW(item, path.data()) != FALSE;
    CoTaskMemFree(item);
    if (!resolved) {
        return std::nullopt;
    }
    path.resize(std::wcslen(path.c_str()));
    return std::filesystem::path(path);
}

std::optional<std::filesystem::path> select_wechat_userdata(HWND owner) {
    BROWSEINFOW dialog{};
    dialog.hwndOwner = owner;
    dialog.lpszTitle = L"Select WeChat data directory";
    dialog.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE item = SHBrowseForFolderW(&dialog);
    if (item == nullptr) return std::nullopt;
    std::wstring path(32768, L'\0');
    const bool resolved = SHGetPathFromIDListW(item, path.data()) != FALSE;
    CoTaskMemFree(item);
    if (!resolved) return std::nullopt;
    path.resize(std::wcslen(path.c_str()));
    return std::filesystem::path(path);
}

std::filesystem::path select_qq_zip_output(
    HWND owner, const std::filesystem::path& suggested) {
    std::vector<wchar_t> buffer(32768, L'\0');
    const auto filename = suggested.filename().wstring();
    std::copy(filename.begin(), filename.end(), buffer.begin());
    constexpr wchar_t filter[] = L"ZIP Files (*.zip)\0*.zip\0All Files (*)\0*\0\0";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrDefExt = L"zip";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&dialog)) {
        return {};
    }
    return std::filesystem::path(buffer.data());
}

std::filesystem::path select_log_output(HWND owner) {
    std::vector<wchar_t> buffer(32768, L'\0');
    constexpr wchar_t filename[] = L"OhMyMeme-logs.txt";
    std::copy(std::begin(filename), std::end(filename), buffer.begin());
    constexpr wchar_t filter[] =
        L"Text Files (*.txt)\0*.txt\0All Files (*)\0*\0\0";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrDefExt = L"txt";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&dialog)) {
        return {};
    }
    return std::filesystem::path(buffer.data());
}

void run_wechat_daily_scheduler() {
    if (!settings_store || !database || hidden_smoke) {
        return;
    }
    std::scoped_lock lock(wechat_daily_mutex);
    if (wechat_daily_thread.joinable()) {
        if (wechat_daily_running.load()) {
            return;
        }
        wechat_daily_thread.join();
    }
    const auto now = ohmymeme::current_qqnt_local_time();
    if (wechat_daily_attempt_date == now.date) {
        return;
    }
    const auto settings = settings_store->get();
    if (!ohmymeme::should_run_wechat_daily_sync(settings, now)) {
        return;
    }
    const auto accounts = settings.value(
        "wechat_auto_sync_accounts", std::vector<std::string>());
    wechat_daily_attempt_date = now.date;
    wechat_daily_running = true;
    wechat_daily_thread = std::thread([accounts] {
        bool complete = !accounts.empty();
        bool refreshed = false;
        for (const auto& account : accounts) {
            try {
                const auto listed = ohmymeme::list_wechat_stickers(
                    std::filesystem::path(account));
                if (listed.value("status", std::string()) != "supported" ||
                    !listed.value("complete", false)) {
                    complete = false;
                    continue;
                }
                const auto result = ohmymeme::sync_wechat_stickers(
                    std::filesystem::path(account), *database,
                    data_api_paths.cache);
                if (result.value("status", std::string()) != "synced") {
                    complete = false;
                }
                refreshed = refreshed || result.value("imported", 0) > 0;
            } catch (...) {
                complete = false;
            }
        }
        try {
            if (complete && settings_store) {
                settings_store->update(
                    {{"wechat_last_auto_sync_date",
                      ohmymeme::current_qqnt_local_time().date}});
            }
            if (refreshed && main_context && main_context->window != nullptr) {
                PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
            }
        } catch (...) {
        }
        wechat_daily_running = false;
    });
}

void run_daily_sync_scheduler() {
    run_wechat_daily_scheduler();
}

void bind_window_methods(WindowContext& context) {
    ohmymeme::WindowApiCallbacks callbacks;
    callbacks.hide = [&context] { ShowWindow(context.window, SW_HIDE); };
    callbacks.open_settings = [] { show_settings_window(); };
    callbacks.close_settings = [&context] { ShowWindow(context.window, SW_HIDE); };
    callbacks.move = [&context](int dx, int dy) {
        move_window(context.window, dx, dy);
    };
    callbacks.start_drag = [](int, int, int) { return false; };
    ohmymeme::bind_window_api(
        context.bridge, callbacks,
        context.is_main ? ohmymeme::WindowApiSurface::Main
                        : ohmymeme::WindowApiSurface::Settings);
}

void bind_main_methods(WindowContext& context) {
    ohmymeme::bind_startup_api(context.bridge);
    ohmymeme::bind_data_api(context.bridge, *database, *settings_store,
                            data_api_paths);
    ohmymeme::InputApiCallbacks input_callbacks;
    input_callbacks.select_files = [&context] {
        return ohmymeme::select_image_files(
            reinterpret_cast<std::uintptr_t>(context.window));
    };
    input_callbacks.select_directory = [&context] {
        return ohmymeme::select_image_directory(
            reinterpret_cast<std::uintptr_t>(context.window));
    };
    input_callbacks.clipboard_files = [&context] {
        return ohmymeme::clipboard_image_files(
            reinterpret_cast<std::uintptr_t>(context.window));
    };
    input_callbacks.cleanup_clipboard_files = [] {
        ohmymeme::cleanup_clipboard_image_files();
    };
    ohmymeme::bind_input_api(context.bridge, *database, data_api_paths.cache,
                             data_api_paths.manifest, input_callbacks, true,
                             current_import_options());
    ohmymeme::bind_network_api(context.bridge, *database, *settings_store,
                               data_api_paths.cache, data_api_paths.manifest,
                               {}, true);
    ohmymeme::bind_sync_api(context.bridge, *sync_service, true, false);
    ohmymeme::ClipboardOutputCallbacks clipboard_callbacks;
    clipboard_callbacks.write = [&context](const auto& payload) {
        return ohmymeme::write_clipboard_payload(
            payload, reinterpret_cast<std::uintptr_t>(context.window));
    };
    clipboard_callbacks.hide = [&context] {
        ShowWindow(context.window, SW_HIDE);
    };
    ohmymeme::bind_clipboard_output_api(
        context.bridge, *database, *settings_store, data_api_paths.cache,
        clipboard_callbacks);
    ohmymeme::ExternalDragCallbacks drag_callbacks;
    drag_callbacks.start = [](const auto& path) {
        return ohmymeme::start_file_drag(path);
    };
    drag_callbacks.set_source_drop_enabled = [&context](bool enabled) {
        Microsoft::WRL::ComPtr<ICoreWebView2Controller4> controller;
        if (context.controller != nullptr &&
            SUCCEEDED(context.controller.As(&controller))) {
            controller->put_AllowExternalDrop(enabled ? TRUE : FALSE);
        }
    };
    drag_callbacks.hide = [&context] {
        ShowWindow(context.window, SW_HIDE);
    };
    ohmymeme::bind_external_drag_api(context.bridge, *database,
                                     data_api_paths.cache, drag_callbacks);
    ohmymeme::SettingsApiCallbacks callbacks;
    callbacks.get_auto_start = [] { return ohmymeme::auto_start_enabled(); };
    callbacks.set_auto_start = [](bool enabled, bool silent) {
        ohmymeme::set_auto_start(enabled, silent,
                                 executable_directory() /
                                     L"ohmymeme_native.exe");
    };
    callbacks.hotkey_changed = [](const std::string& value) {
        if (!hidden_smoke &&
            !apply_hotkey(kWindowHotkey, value, window_hotkey)) {
            throw std::runtime_error("hotkey_conflict");
        }
    };
    callbacks.quick_collect_hotkey_changed = [](const std::string& value) {
        if (!hidden_smoke && !apply_hotkey(kQuickCollectHotkey, value,
                                            quick_collect_hotkey)) {
            throw std::runtime_error("hotkey_conflict");
        }
    };
    ohmymeme::bind_settings_api(context.bridge, *settings_store, callbacks,
                                ohmymeme::SettingsApiSurface::Main);
    ohmymeme::bind_update_api(context.bridge, *update_service, [] {
        if (main_context && main_context->window != nullptr) {
            DestroyWindow(main_context->window);
        }
    });
    bind_window_methods(context);
}

void bind_settings_methods(WindowContext& context) {
    ohmymeme::SettingsApiCallbacks callbacks;
    callbacks.get_auto_start = [] { return ohmymeme::auto_start_enabled(); };
    callbacks.set_auto_start = [](bool enabled, bool silent) {
        ohmymeme::set_auto_start(enabled, silent,
                                 executable_directory() /
                                     L"ohmymeme_native.exe");
    };
    callbacks.hotkey_changed = [](const std::string& value) {
        if (!hidden_smoke &&
            !apply_hotkey(kWindowHotkey, value, window_hotkey)) {
            throw std::runtime_error("hotkey_conflict");
        }
    };
    callbacks.quick_collect_hotkey_changed = [](const std::string& value) {
        if (!hidden_smoke && !apply_hotkey(kQuickCollectHotkey, value,
                                            quick_collect_hotkey)) {
            throw std::runtime_error("hotkey_conflict");
        }
    };
    callbacks.refresh_main = [] {
        if (main_context && main_context->window != nullptr) {
            PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
        }
    };
    callbacks.get_hidden_collections = [] {
        return ohmymeme::hidden_collections(*database, *settings_store);
    };
    callbacks.set_collection_hidden = [](long long id, bool hidden) {
        return ohmymeme::set_collection_hidden(*database, *settings_store, id,
                                               hidden);
    };
    callbacks.reset_collection_visibility = [] {
        database->unhide_all_collections();
    };
    ohmymeme::bind_settings_api(context.bridge, *settings_store, callbacks,
                                ohmymeme::SettingsApiSurface::Settings);
    ohmymeme::InputApiCallbacks input_callbacks;
    input_callbacks.select_files = [&context] {
        return ohmymeme::select_image_files(
            reinterpret_cast<std::uintptr_t>(context.window));
    };
    ohmymeme::bind_input_api(context.bridge, *database, data_api_paths.cache,
                             data_api_paths.manifest, input_callbacks, false,
                             current_import_options());
    ohmymeme::NetworkApiCallbacks network_callbacks;
    network_callbacks.choose_log_output = [&context] {
        return select_log_output(context.window);
    };
    network_callbacks.diagnostic_state = [] { return sync_service->progress(); };
    ohmymeme::bind_network_api(context.bridge, *database, *settings_store,
                               data_api_paths.cache, data_api_paths.manifest,
                               network_callbacks, false);
    ohmymeme::SyncApiCallbacks sync_callbacks;
    sync_callbacks.refresh_main = callbacks.refresh_main;
    ohmymeme::bind_sync_api(context.bridge, *sync_service, false, true,
                            sync_callbacks);
    ohmymeme::QqntApiCallbacks qqnt_callbacks;
    qqnt_callbacks.pick_ini = [&context] {
        return select_qqnt_ini(context.window);
    };
    qqnt_callbacks.pick_userdata = [&context] {
        return select_qqnt_userdata(context.window);
    };
    ohmymeme::bind_qqnt_api(context.bridge, *qqnt_service, *settings_store,
                            qqnt_callbacks);
    ohmymeme::bind_wechat_probe_api(
        context.bridge, *database, data_api_paths.cache, [] {
            if (main_context && main_context->window != nullptr) {
                PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
            }
        }, [&context] {
            return select_wechat_userdata(context.window).value_or(
                std::filesystem::path{});
        });
    ohmymeme::AdbImportCallbacks adb_callbacks;
    adb_callbacks.choose_output = [&context](const auto& suggested) {
        return select_qq_zip_output(context.window, suggested);
    };
    adb_callbacks.open_folder = [] {
        const auto path = data_path() / L".adb";
        std::error_code error;
        std::filesystem::create_directories(path, error);
        if (error) {
            return false;
        }
        return reinterpret_cast<std::intptr_t>(ShellExecuteW(
                   nullptr, L"open", path.c_str(), nullptr, nullptr,
                   SW_SHOWNORMAL)) > 32;
    };
    adb_callbacks.open_help = [] {
        const auto path = executable_directory() / L"resources" /
                          L"adb-help.txt";
        return reinterpret_cast<std::intptr_t>(ShellExecuteW(
                   nullptr, L"open", path.c_str(), nullptr, nullptr,
                   SW_SHOWNORMAL)) > 32;
    };
    ohmymeme::bind_adb_import_api(context.bridge, *adb_import_service,
                                  adb_callbacks);
    ohmymeme::bind_update_api(context.bridge, *update_service, [] {
        if (main_context && main_context->window != nullptr) {
            DestroyWindow(main_context->window);
        }
    });
    bind_window_methods(context);
}

HRESULT initialize_webview(WindowContext& context) {
    WindowContext* stable_context = &context;
    return CreateCoreWebView2EnvironmentWithOptions(
        nullptr, webview_data_path.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [stable_context](HRESULT result,
                             ICoreWebView2Environment* environment) -> HRESULT {
                if (FAILED(result) || environment == nullptr) {
                    report_error(stable_context->window,
                                 L"WebView2 environment initialization failed.");
                    return result;
                }
                return environment->CreateCoreWebView2Controller(
                    stable_context->window,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [stable_context](
                            HRESULT controller_result,
                            ICoreWebView2Controller* created_controller) -> HRESULT {
                            if (FAILED(controller_result) ||
                                created_controller == nullptr) {
                                report_error(
                                    stable_context->window,
                                    L"WebView2 controller initialization failed.");
                                return controller_result;
                            }

                            stable_context->controller = created_controller;
                            stable_context->controller->get_CoreWebView2(
                                &stable_context->webview);
                            resize_webview(*stable_context);

                            const auto script =
                                widen(ohmymeme::bridge_bootstrap_script());
                            stable_context->webview
                                ->AddScriptToExecuteOnDocumentCreated(script.c_str(),
                                                                      nullptr);

                            stable_context->webview->add_NavigationStarting(
                                Callback<ICoreWebView2NavigationStartingEventHandler>(
                                    [](ICoreWebView2*,
                                       ICoreWebView2NavigationStartingEventArgs* args)
                                        -> HRESULT {
                                        LPWSTR raw_uri = nullptr;
                                        const HRESULT uri_result =
                                            args->get_Uri(&raw_uri);
                                        if (FAILED(uri_result) ||
                                            raw_uri == nullptr) {
                                            return uri_result;
                                        }
                                        const bool allowed =
                                            http_server != nullptr &&
                                            ohmymeme::is_allowed_webview_navigation(
                                                raw_uri,
                                                http_server->port());
                                        CoTaskMemFree(raw_uri);
                                        return allowed ? S_OK
                                                       : args->put_Cancel(TRUE);
                                    })
                                    .Get(),
                                nullptr);

                            stable_context->webview->add_WebMessageReceived(
                                Callback<
                                    ICoreWebView2WebMessageReceivedEventHandler>(
                                    [stable_context](
                                        ICoreWebView2*,
                                        ICoreWebView2WebMessageReceivedEventArgs* args)
                                        -> HRESULT {
                                        LPWSTR raw_message = nullptr;
                                        const HRESULT message_result =
                                            args->TryGetWebMessageAsString(
                                                &raw_message);
                                        if (FAILED(message_result) ||
                                            raw_message == nullptr) {
                                            return message_result;
                                        }
                                        std::string message =
                                            narrow(std::wstring_view(raw_message));
                                        CoTaskMemFree(raw_message);
                                        stable_context->async_bridge->dispatch(
                                            std::move(message),
                                            [window = stable_context->window](
                                                std::string response) {
                                                auto* value = new std::wstring(
                                                    widen(response));
                                                if (!PostMessageW(
                                                        window,
                                                        kBridgeResponseMessage,
                                                        0,
                                                        reinterpret_cast<LPARAM>(
                                                            value))) {
                                                    delete value;
                                                }
                                            });
                                        return S_OK;
                                    })
                                    .Get(),
                                nullptr);

                            const auto url =
                                L"http://127.0.0.1:" +
                                std::to_wstring(http_server->port()) +
                                stable_context->route;
                            return stable_context->webview->Navigate(url.c_str());
                        })
                        .Get());
            })
            .Get());
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam,
                             LPARAM lparam) {
    auto* context = reinterpret_cast<WindowContext*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        context = static_cast<WindowContext*>(create->lpCreateParams);
        context->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(context));
    }

    switch (message) {
        default:
            if (message == kShutdownForUpdateMessage) {
                shutdown_requested = true;
                // Leave the window procedure immediately; resource teardown runs
                // after the message loop so the installer never waits on WebView2
                // destruction while SendMessageTimeoutW is still blocked.
                PostQuitMessage(0);
                return 0;
            }
            if (message == kTrayMessage) {
                if (lparam == WM_LBUTTONDBLCLK) {
                    show_main_window();
                } else if (lparam == WM_RBUTTONUP ||
                           lparam == WM_CONTEXTMENU) {
                    show_tray_menu();
                }
                return 0;
            }
            return DefWindowProcW(window, message, wparam, lparam);
        case WM_SIZE:
            if (context != nullptr) {
                resize_webview(*context);
                apply_window_shape(window);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_NCCALCSIZE:
            return 0;
        case WM_NCHITTEST:
            if (context != nullptr && context->resizable) {
                RECT bounds{};
                GetWindowRect(window, &bounds);
                const UINT dpi = GetDpiForWindow(window);
                int edge = MulDiv(8, static_cast<int>(dpi), 96);
                if (edge < 6) {
                    edge = 6;
                }
                const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                const bool left = point.x < bounds.left + edge;
                const bool right = point.x >= bounds.right - edge;
                const bool top = point.y < bounds.top + edge;
                const bool bottom = point.y >= bounds.bottom - edge;
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
            }
            return HTCLIENT;
        case WM_DPICHANGED:
            if (context != nullptr) {
                const auto* suggested = reinterpret_cast<RECT*>(lparam);
                SetWindowPos(window, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOACTIVATE | SWP_NOZORDER);
                apply_window_shape(window);
            }
            return 0;
        case WM_CLOSE:
            if (shutdown_requested && context != nullptr && context->is_main) {
                DestroyWindow(window);
            } else if (context != nullptr) {
                ShowWindow(window, SW_HIDE);
            }
            return 0;
        case WM_HOTKEY:
            if (wparam == kWindowHotkey) {
                toggle_main_window();
            } else if (wparam == kQuickCollectHotkey) {
                run_quick_collect();
            }
            return 0;
        case WM_TIMER:
            if (wparam == kQqntSchedulerTimer) {
                run_daily_sync_scheduler();
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wparam) == kTrayShow) {
                show_main_window();
            } else if (LOWORD(wparam) == kTraySettings) {
                show_settings_window();
            } else if (LOWORD(wparam) == kTrayExit) {
                DestroyWindow(window);
            }
            return 0;
        case kRefreshDataMessage:
            if (main_context && main_context->webview) {
                main_context->webview->ExecuteScript(
                    L"refreshAfterExternalChange();",
                    nullptr);
            }
            if (settings_context && settings_context->webview) {
                settings_context->webview->ExecuteScript(
                    L"if (typeof refreshFavoriteSourceCounts === 'function') { "
                    L"refreshFavoriteSourceCounts(); }",
                    nullptr);
            }
            return 0;
        case kBridgeResponseMessage: {
            std::unique_ptr<std::wstring> response(
                reinterpret_cast<std::wstring*>(lparam));
            if (context != nullptr && context->webview && response) {
                context->webview->PostWebMessageAsString(response->c_str());
            }
            return 0;
        }
        case WM_DESTROY:
            if (context != nullptr) {
                context->controller.Reset();
                context->webview.Reset();
                if (context->is_main) {
                    KillTimer(window, kQqntSchedulerTimer);
                    remove_shell_integrations();
                    if (settings_context && settings_context->window != nullptr) {
                        DestroyWindow(settings_context->window);
                    }
                    http_server.reset();
                    PostQuitMessage(0);
                }
            }
            return 0;
    }
}

std::unique_ptr<WindowContext> create_window(const ohmymeme::WindowSpec& spec,
                                             bool is_main,
                                             std::wstring route) {
    auto context = std::make_unique<WindowContext>();
    context->is_main = is_main;
    context->resizable = spec.resizable;
    context->route = std::move(route);
    if (is_main) {
        bind_main_methods(*context);
    } else {
        bind_settings_methods(*context);
    }
    context->async_bridge =
        std::make_unique<ohmymeme::AsyncBridgeDispatcher>(
            context->bridge,
            std::set<std::string>{"sync_push", "sync_pull", "run_auto_sync",
                                  "qqnt_check_env", "qqnt_refresh",
                                  "qqnt_pick_ini", "qqnt_pick_userdata",
                                  "check_connectivity", "get_remote_orphans",
                                  "inspect_wechat_environment",
                                  "list_wechat_stickers",
                                  "import_wechat_stickers",
                                  "sync_wechat_stickers"});

    DWORD style = WS_POPUP | WS_CLIPCHILDREN;
    UINT dpi = GetDpiForSystem();
    if (dpi == 0) {
        dpi = 96;
    }
    const int logical_width =
        ohmymeme::scale_window_dimension(spec.width, dpi);
    const int logical_height =
        ohmymeme::scale_window_dimension(spec.height, dpi);
    RECT bounds{0, 0, logical_width, logical_height};
    AdjustWindowRectEx(&bounds, style, FALSE, 0);
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    const int x = hidden_smoke
                      ? -32000
                      : (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    const int y = hidden_smoke
                      ? -32000
                      : (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    HWND window = CreateWindowExW(
        WS_EX_APPWINDOW, kWindowClass, spec.title.data(), style, x, y, width,
        height, nullptr, nullptr, application_instance, context.get());
    if (window == nullptr) {
        return nullptr;
    }
    SendMessageW(window, WM_SETICON, ICON_BIG,
                 reinterpret_cast<LPARAM>(application_icon_big));
    SendMessageW(window, WM_SETICON, ICON_SMALL,
                 reinterpret_cast<LPARAM>(application_icon_small));
    apply_window_shape(window);

    if (FAILED(initialize_webview(*context))) {
        DestroyWindow(window);
        return nullptr;
    }
    return context;
}

void show_settings_window() {
    if (!settings_context) {
        settings_context = create_window(ohmymeme::settings_window_spec(), false,
                                         L"/settings/");
        if (!settings_context) {
            report_error(main_context ? main_context->window : nullptr,
                         L"Settings window initialization failed.");
            return;
        }
    }
    ShowWindow(settings_context->window,
               hidden_smoke ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
    UpdateWindow(settings_context->window);
    if (settings_context->webview) {
        settings_context->webview->ExecuteScript(
            L"if (typeof refreshHiddenCollections === 'function') { "
            L"refreshHiddenCollections(); }",
            nullptr);
    }
    if (!hidden_smoke) {
        SetForegroundWindow(settings_context->window);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    establish_process_dpi_awareness();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX |
                 SEM_NOOPENFILEERRORBOX);
    if (const auto target = shutdown_target_from_command_line()) {
        return request_shutdown_for_executable(*target);
    }
    hidden_smoke = ohmymeme::command_line_has_flag(GetCommandLineW(),
                                                   L"--hidden-smoke");
    silent_start = ohmymeme::command_line_has_flag(GetCommandLineW(),
                                                    L"--silent");
    const auto mutex_name = hidden_smoke
                                ? std::wstring(
                                      L"Local\\OhMyMemeNativeHiddenSmokeSingleton")
                                : ohmymeme::singleton_mutex_name(
                                      executable_directory() /
                                      L"ohmymeme_native.exe");
    singleton_mutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    if (singleton_mutex == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (singleton_mutex != nullptr) {
            CloseHandle(singleton_mutex);
            singleton_mutex = nullptr;
        }
        return 0;
    }
    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com_result)) {
        return 1;
    }

    application_instance = instance;
    const auto runtime_data = data_path();
    const auto runtime_settings = settings_path();
    if (!run_first_migration(runtime_data, runtime_settings)) {
        CoUninitialize();
        return 0;
    }
    webview_data_path = ohmymeme::webview_user_data_path(runtime_data);
    data_api_paths = {runtime_data / L"cache", runtime_data / L"thumbnails",
                      runtime_data / L"meme-index.json"};
    settings_store =
        std::make_unique<ohmymeme::SettingsStore>(runtime_settings);
    database = std::make_unique<ohmymeme::Database>(runtime_data / L"memes.db");
    update_service = std::make_unique<ohmymeme::UpdateService>();
    sync_service = std::make_unique<ohmymeme::SyncService>(
        *database, *settings_store, data_api_paths.cache,
        runtime_data / L"thumbnails", data_api_paths.manifest,
        ohmymeme::create_configured_sync_backend);
    qqnt_service = std::make_unique<ohmymeme::QqntService>(
        *database, *settings_store, runtime_data, data_api_paths.cache,
        data_api_paths.manifest);
    adb_import_service =
        std::make_unique<ohmymeme::AdbImportService>(runtime_data);
    qqnt_service->set_refresh_callback([] {
        if (main_context && main_context->window != nullptr) {
            PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
        }
    });
    http_server = std::make_unique<ohmymeme::LoopbackHttpServer>(
        executable_directory() / L"resources" / L"webui", database.get(),
        data_api_paths.cache, data_api_paths.thumbnails,
        data_api_paths.manifest);
    if (!http_server->start()) {
        report_error(nullptr, L"Local web server initialization failed.");
        http_server.reset();
        adb_import_service.reset();
        qqnt_service.reset();
        sync_service.reset();
        settings_store.reset();
        database.reset();
        update_service.reset();
        CoUninitialize();
        return 2;
    }

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.hInstance = instance;
    window_class.lpfnWndProc = window_proc;
    window_class.lpszClassName = kWindowClass;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = nullptr;
    application_icon_big = load_application_icon(GetSystemMetrics(SM_CXICON),
                                                 GetSystemMetrics(SM_CYICON));
    application_icon_small =
        load_application_icon(GetSystemMetrics(SM_CXSMICON),
                              GetSystemMetrics(SM_CYSMICON));
    window_class.hIcon = application_icon_big;
    window_class.hIconSm = application_icon_small;
    if (RegisterClassExW(&window_class) == 0) {
        http_server.reset();
        adb_import_service.reset();
        qqnt_service.reset();
        sync_service.reset();
        settings_store.reset();
        database.reset();
        update_service.reset();
        CoUninitialize();
        return 3;
    }

    main_context =
        create_window(ohmymeme::main_window_spec(), true, L"/");
    if (!main_context) {
        http_server.reset();
        adb_import_service.reset();
        qqnt_service.reset();
        sync_service.reset();
        settings_store.reset();
        database.reset();
        update_service.reset();
        CoUninitialize();
        return 4;
    }

    if (!hidden_smoke) {
        add_tray_icon();
        const auto settings = settings_store->get();
        const auto configured_window_hotkey =
            settings.value("hotkey", std::string("Ctrl+Alt+N"));
        if (!apply_hotkey(kWindowHotkey, configured_window_hotkey,
                          window_hotkey) &&
            (configured_window_hotkey == "Ctrl+Alt+N" ||
             !apply_hotkey(kWindowHotkey, "Ctrl+Alt+N", window_hotkey))) {
            notify_user(L"快捷键", L"窗口快捷键注册失败。", NIIF_WARNING);
        }
        const auto configured_quick_collect_hotkey = settings.value(
            "quick_collect_hotkey", std::string("Ctrl+Alt+M"));
        if (!apply_hotkey(kQuickCollectHotkey, configured_quick_collect_hotkey,
                          quick_collect_hotkey) &&
            (configured_quick_collect_hotkey == "Ctrl+Alt+M" ||
             !apply_hotkey(kQuickCollectHotkey, "Ctrl+Alt+M",
                           quick_collect_hotkey))) {
            notify_user(L"快捷键", L"快捷收藏热键注册失败。", NIIF_WARNING);
        }
        SetTimer(main_context->window, kQqntSchedulerTimer, 30000, nullptr);
        run_daily_sync_scheduler();
    }

    if (hidden_smoke) {
        ShowWindow(main_context->window, SW_SHOWNOACTIVATE);
        UpdateWindow(main_context->window);
    } else if (!silent_start) {
        ShowWindow(main_context->window, show_command);
        UpdateWindow(main_context->window);
    }
    if (hidden_smoke) {
        show_settings_window();
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (sync_service) {
        sync_service->cancel();
    }
    if (settings_context && settings_context->async_bridge) {
        settings_context->async_bridge->stop();
    }
    if (main_context && main_context->async_bridge) {
        main_context->async_bridge->stop();
    }
    remove_shell_integrations();
    {
        std::scoped_lock lock(wechat_daily_mutex);
        if (wechat_daily_thread.joinable()) {
            wechat_daily_thread.join();
        }
    }
    settings_context.reset();
    main_context.reset();
    adb_import_service.reset();
    qqnt_service.reset();
    sync_service.reset();
    settings_store.reset();
    database.reset();
    update_service.reset();
    if (hidden_smoke) {
        std::error_code cleanup_error;
        std::filesystem::remove_all(std::filesystem::temp_directory_path() /
                                        L"OhMyMemeNativeHiddenSmoke",
                                    cleanup_error);
    }
    CoUninitialize();
    if (singleton_mutex != nullptr) {
        CloseHandle(singleton_mutex);
        singleton_mutex = nullptr;
    }
    return static_cast<int>(message.wParam);
}
