#include "ohmymeme/adb_import.h"
#include "ohmymeme/application_api.h"
#include "ohmymeme/async_bridge.h"
#include "ohmymeme/bridge_script.h"
#include "ohmymeme/clipboard_output.h"
#include "ohmymeme/data_api.h"
#include "ohmymeme/database.h"
#include "ohmymeme/diagnostic_log.h"
#include "ohmymeme/embedding_index.h"
#include "ohmymeme/bge_m3_runtime.h"
#include "ohmymeme/meme_understanding_pipeline.h"
#include "ohmymeme/model_asset_registry.h"
#include "ohmymeme/multimodal_runtime.h"
#include "ohmymeme/external_drag.h"
#include "ohmymeme/loopback_http_server.h"
#include "ohmymeme/input_api.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/platform_util.h"
#include "ohmymeme/qqnt_import.h"
#include "ohmymeme/recommendation_service.h"
#include "ohmymeme/runtime_paths.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/migration.h"
#include "ohmymeme/navigation_policy.h"
#include "ohmymeme/network_api.h"
#include "ohmymeme/settings_api.h"
#include "ohmymeme/shell_integration.h"
#include "ohmymeme/sync_service.h"
#include "ohmymeme/suggestion_controller.h"
#include "ohmymeme/suggestion_diagnostics.h"
#include "ohmymeme/suggestion_activity_monitor.h"
#include "ohmymeme/suggestion_vocabulary.h"
#include "ohmymeme/default_suggestion_dictionary.h"
#include "ohmymeme/suggestion_build_scheduler.h"
#include "ohmymeme/suggestion_quality_gate.h"
#include "ohmymeme/suggestion_window.h"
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
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <fstream>
#include <mutex>
#include <iterator>
#include <memory>
#include <map>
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
constexpr UINT kSuggestionResultsMessage = WM_APP + 4;
constexpr UINT kSuggestionActivityMessage = WM_APP + 5;
constexpr WPARAM kSuggestionTextChangedActivity = 1;
constexpr UINT_PTR kQqntSchedulerTimer = 2001;
constexpr UINT_PTR kSuggestionProbeTimer = 2002;
constexpr UINT kTrayShow = 1001;
constexpr UINT kTraySettings = 1002;
constexpr UINT kTrayExit = 1003;
constexpr int kWindowHotkey = 1;
constexpr int kQuickCollectHotkey = 2;
constexpr int kAppIcon = 101;
constexpr UINT kShutdownForUpdateMessage = WM_APP + 100;
constexpr UINT kShowExistingInstanceMessage = WM_APP + 101;
constexpr char kSuggestionKeywordVersion[] = "2";

struct WindowContext {
    HWND window = nullptr;
    bool is_main = false;
    bool resizable = false;
    std::wstring route;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    ohmymeme::BridgeDispatcher bridge;
    std::unique_ptr<ohmymeme::AsyncBridgeDispatcher> read_bridge;
    std::unique_ptr<ohmymeme::AsyncBridgeDispatcher> async_bridge;
};

bool low_latency_bridge_method(const std::string& request) {
    static const std::set<std::string> methods = {
        "get_settings", "get_init_data", "search_memes", "get_tags",
        "get_collections", "get_suggestion_model_progress"};
    try {
        return methods.contains(
            nlohmann::json::parse(request).value("method", std::string()));
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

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
std::unique_ptr<ohmymeme::RecommendationService> recommendation_service;
std::unique_ptr<ohmymeme::EmbeddingModelManager> embedding_model_manager;
std::shared_ptr<ohmymeme::ModelAssetProvisioner> model_asset_provisioner;
ohmymeme::ModelAssetValidationCache model_asset_validation_cache;
std::mutex model_asset_status_mutex;
ohmymeme::ModelAssetRegistryResult model_asset_registry_snapshot;
std::unique_ptr<ohmymeme::EmbeddingIndex> embedding_index;
std::unique_ptr<ohmymeme::RuntimeTextIndex> runtime_text_index;
std::unique_ptr<ohmymeme::MultimodalIndexStore> multimodal_index_store;
std::mutex embedding_mutex;
std::mutex model_asset_mutex;
std::atomic_bool multimodal_assets_ready = false;
std::mutex multimodal_progress_mutex;
ohmymeme::IndexBuildProgress multimodal_build_progress;
std::map<std::string, ohmymeme::RuntimeProviderDiagnostics>
    multimodal_provider_diagnostics;
std::string multimodal_active_version;
std::string multimodal_model_contract;
std::chrono::steady_clock::time_point multimodal_build_started_at;
std::thread embedding_prepare_thread;
std::atomic_bool embedding_prepare_running = false;
std::atomic_bool embedding_prepare_cleanup_running = false;
std::atomic_bool embedding_index_dirty = false;
std::atomic_bool embedding_build_cancel_requested = false;
std::mutex embedding_resource_wait_mutex;
std::condition_variable embedding_resource_wait_changed;
std::uint64_t embedding_resource_recheck_generation = 0;
ohmymeme::SuggestionRuntimeReleaseController runtime_release_controller;
std::atomic<std::uint64_t> embedding_items_done = 0;
std::atomic<std::uint64_t> embedding_items_total = 0;
std::unique_ptr<ohmymeme::SuggestionWindow> suggestion_window;
std::unique_ptr<ohmymeme::SuggestionController> suggestion_controller;
ohmymeme::SuggestionActivityMonitor suggestion_activity_monitor;
ohmymeme::InputTextEventSubscription suggestion_text_subscription;
HWINEVENTHOOK suggestion_foreground_hook = nullptr;
HWINEVENTHOOK suggestion_focus_hook = nullptr;
ohmymeme::SuggestionDiagnostics suggestion_diagnostics;
ohmymeme::SuggestionVocabulary suggestion_vocabulary;
std::mutex suggestion_vocabulary_mutex;
std::shared_ptr<const std::vector<ohmymeme::VocabularyEntry>>
    suggestion_vocabulary_snapshot =
        std::make_shared<const std::vector<ohmymeme::VocabularyEntry>>();
std::unique_ptr<WindowContext> main_context;
std::unique_ptr<WindowContext> settings_context;

std::filesystem::path executable_directory();
bool embedding_build_cancelled();
ohmymeme::SemanticDocument parse_semantic_document(const std::string& text);

struct SuggestionQueryResult {
    ohmymeme::TextSnapshot snapshot;
    std::vector<ohmymeme::Recommendation> recommendations;
};

ohmymeme::SuggestionTriggerStrategy suggestion_trigger_strategy() {
    const auto value = settings_store
                           ? settings_store->get().value(
                                 "suggestion_trigger_strategy",
                                 std::string("balanced"))
                           : std::string("balanced");
    if (value == "conservative") {
        return ohmymeme::SuggestionTriggerStrategy::conservative;
    }
    if (value == "aggressive") {
        return ohmymeme::SuggestionTriggerStrategy::aggressive;
    }
    return ohmymeme::SuggestionTriggerStrategy::balanced;
}

std::mutex suggestion_query_mutex;
std::condition_variable suggestion_query_changed;
std::optional<ohmymeme::TextSnapshot> suggestion_query_pending;
std::thread suggestion_query_thread;
bool suggestion_query_stopping = false;

void schedule_suggestion_probe_timer() {
    if (!main_context || !main_context->window) return;
    KillTimer(main_context->window, kSuggestionProbeTimer);
    const auto delay = suggestion_activity_monitor.next_probe_delay(
        ohmymeme::SuggestionActivityMonitor::Clock::now());
    if (!delay) return;
    const auto milliseconds = static_cast<UINT>((std::max<long long>)(
        1, delay->count()));
    SetTimer(main_context->window, kSuggestionProbeTimer, milliseconds,
             nullptr);
}

void process_suggestion_activity() {
    if (!suggestion_controller || !settings_store) return;
    const auto settings = settings_store->get();
    const bool enabled = settings.value("smart_suggestion_enabled", false) &&
                         suggestion_activity_monitor.active();
    suggestion_controller->set_enabled(enabled);
    if (!enabled) {
        suggestion_text_subscription.clear();
        suggestion_activity_monitor.mark_editor_inactive();
        schedule_suggestion_probe_timer();
        return;
    }
    const auto now = ohmymeme::SuggestionActivityMonitor::Clock::now();
    while (const auto probe =
               suggestion_activity_monitor.take_due_probe(now)) {
        const auto triggers_before = suggestion_diagnostics.snapshot().triggers;
        if (suggestion_controller->tick(now)) {
            suggestion_diagnostics.record(
                ohmymeme::SuggestionDiagnosticEvent::editor_accepted);
            if (probe->reason == "focus_retry") {
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::recovery_success);
            } else if (probe->reason == "watchdog") {
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::watchdog_recovery);
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::no_text_event);
            }
            if (probe->reason == "text_event" &&
                suggestion_diagnostics.snapshot().triggers ==
                    triggers_before) {
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::no_trigger);
            }
            suggestion_activity_monitor.mark_editor_active(now);
            if (!suggestion_text_subscription.active() &&
                suggestion_text_subscription.subscribe_current([] {
                    if (main_context && main_context->window) {
                        PostMessageW(main_context->window,
                                     kSuggestionActivityMessage,
                                     kSuggestionTextChangedActivity, 0);
                    }
                })) {
                suggestion_activity_monitor.mark_text_events_subscribed(now);
                ohmymeme::write_diagnostic_log(
                    "suggestion_activity", "text_events_subscribed");
            }
        } else {
            const auto target = ohmymeme::inspect_foreground_input();
            suggestion_diagnostics.record(
                target.kind == ohmymeme::InputClientKind::unknown ||
                        target.window == 0
                    ? ohmymeme::SuggestionDiagnosticEvent::no_target
                    : ohmymeme::SuggestionDiagnosticEvent::control_rejected);
            suggestion_text_subscription.clear();
            suggestion_activity_monitor.mark_editor_inactive();
        }
    }
    schedule_suggestion_probe_timer();
}

void CALLBACK suggestion_win_event(HWINEVENTHOOK, DWORD event, HWND window,
                                   LONG, LONG, DWORD, DWORD) {
    if (!main_context || !main_context->window) return;
    if (event == EVENT_SYSTEM_FOREGROUND) {
        PostMessageW(main_context->window, kSuggestionActivityMessage,
                     EVENT_SYSTEM_FOREGROUND,
                     reinterpret_cast<LPARAM>(window));
    } else if (event == EVENT_OBJECT_FOCUS) {
        PostMessageW(main_context->window, kSuggestionActivityMessage,
                     EVENT_OBJECT_FOCUS,
                     reinterpret_cast<LPARAM>(window));
    }
}

void start_suggestion_activity_monitor() {
    suggestion_foreground_hook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        suggestion_win_event, 0, 0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    suggestion_focus_hook = SetWinEventHook(
        EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr, suggestion_win_event,
        0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    const auto foreground = GetForegroundWindow();
    suggestion_activity_monitor.on_foreground(
        ohmymeme::classify_input_window(
            reinterpret_cast<std::uintptr_t>(foreground)),
        reinterpret_cast<std::uintptr_t>(foreground),
        ohmymeme::SuggestionActivityMonitor::Clock::now());
    schedule_suggestion_probe_timer();
}

void stop_suggestion_activity_monitor() {
    suggestion_text_subscription.clear();
    if (suggestion_foreground_hook) {
        UnhookWinEvent(suggestion_foreground_hook);
        suggestion_foreground_hook = nullptr;
    }
    if (suggestion_focus_hook) {
        UnhookWinEvent(suggestion_focus_hook);
        suggestion_focus_hook = nullptr;
    }
    if (main_context && main_context->window) {
        KillTimer(main_context->window, kSuggestionProbeTimer);
    }
    suggestion_activity_monitor.on_foreground(
        ohmymeme::InputClientKind::unknown, 0,
        ohmymeme::SuggestionActivityMonitor::Clock::now());
}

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

std::filesystem::path data_path();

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

std::string embedding_status_name(ohmymeme::EmbeddingProvisionStatus status) {
    switch (status) {
        case ohmymeme::EmbeddingProvisionStatus::downloading:
            return "downloading";
        case ohmymeme::EmbeddingProvisionStatus::validating:
            return "validating";
        case ohmymeme::EmbeddingProvisionStatus::building:
            return "building";
        case ohmymeme::EmbeddingProvisionStatus::ready:
            return "ready";
        case ohmymeme::EmbeddingProvisionStatus::error:
            return "error";
        case ohmymeme::EmbeddingProvisionStatus::cancelled:
            return "cancelled";
        case ohmymeme::EmbeddingProvisionStatus::not_ready:
        default:
            return "not_ready";
    }
}

std::string model_asset_provision_status_name(
    ohmymeme::ModelAssetProvisionStatus status) {
    switch (status) {
        case ohmymeme::ModelAssetProvisionStatus::downloading:
            return "downloading";
        case ohmymeme::ModelAssetProvisionStatus::validating:
            return "validating";
        case ohmymeme::ModelAssetProvisionStatus::ready:
            return "ready";
        case ohmymeme::ModelAssetProvisionStatus::error:
            return "error";
        case ohmymeme::ModelAssetProvisionStatus::cancelled:
            return "cancelled";
        case ohmymeme::ModelAssetProvisionStatus::not_ready:
        default:
            return "not_ready";
    }
}

std::filesystem::path packaged_model_asset_manifest() {
    return executable_directory() / L"resources" / L"models" /
           L"model-assets.json";
}

std::filesystem::path user_model_asset_manifest() {
    return data_path() / L"suggestion-model" / L"model-assets.json";
}

ohmymeme::ModelAssetRegistryResult publish_packaged_model_asset_registry() {
    auto result = ohmymeme::publish_model_asset_registry(
        packaged_model_asset_manifest(), user_model_asset_manifest());
    {
        std::scoped_lock lock(model_asset_status_mutex);
        model_asset_registry_snapshot = result;
    }
    model_asset_validation_cache.invalidate();
    return result;
}

ohmymeme::ModelAssetValidationResult provision_multimodal_model_assets(
    const ohmymeme::ModelAssetRegistry& registry) {
    const auto model_directory = data_path() / L"suggestion-model";
    auto validation = model_asset_validation_cache.refresh(model_directory,
                                                           registry);
    if (validation.status == ohmymeme::ModelAssetValidationStatus::ready) {
        multimodal_assets_ready = true;
        return validation;
    }

    std::shared_ptr<ohmymeme::ModelAssetProvisioner> provisioner;
    {
        std::scoped_lock lock(model_asset_mutex);
        if (!model_asset_provisioner) {
            model_asset_provisioner =
                std::make_shared<ohmymeme::ModelAssetProvisioner>(
                    model_directory, registry);
        }
        provisioner = model_asset_provisioner;
    }
    if (!provisioner->start()) {
        const auto progress = provisioner->progress();
        if (progress.status != ohmymeme::ModelAssetProvisionStatus::ready) {
            return {ohmymeme::ModelAssetValidationStatus::missing,
                    progress.error.empty() ? "MODEL_ASSET_DOWNLOAD_FAILED"
                                           : progress.error,
                    {}};
        }
    } else if (!provisioner->wait(std::chrono::hours(8))) {
        provisioner->cancel();
        return {ohmymeme::ModelAssetValidationStatus::missing,
                "MODEL_ASSET_DOWNLOAD_TIMEOUT", {}};
    }
    const auto progress = provisioner->progress();
    if (progress.status != ohmymeme::ModelAssetProvisionStatus::ready) {
        return {ohmymeme::ModelAssetValidationStatus::missing,
                progress.status == ohmymeme::ModelAssetProvisionStatus::cancelled
                    ? "MODEL_ASSET_DOWNLOAD_CANCELLED"
                    : (progress.error.empty() ? "MODEL_ASSET_DOWNLOAD_FAILED"
                                              : progress.error),
                {}};
    }
    validation = model_asset_validation_cache.refresh(model_directory, registry);
    multimodal_assets_ready =
        validation.status == ohmymeme::ModelAssetValidationStatus::ready;
    return validation;
}

struct MultimodalRuntimeBundle {
    std::unique_ptr<ohmymeme::OcrRuntime> ocr;
    std::unique_ptr<ohmymeme::VisualRuntime> visual;
    std::unique_ptr<ohmymeme::QwenVlRuntime> vlm;
    std::unique_ptr<ohmymeme::BgeM3Runtime> fusion;

    void release() {
        if (vlm) {
            vlm->release();
        }
        if (fusion) {
            fusion->release();
        }
        ocr.reset();
        visual.reset();
        vlm.reset();
        fusion.reset();
    }
};

struct ConfiguredMultimodalPipeline {
    std::unique_ptr<ohmymeme::MemeUnderstandingPipeline> pipeline;
    std::shared_ptr<MultimodalRuntimeBundle> runtimes;
    std::string execution_provider = "cpu";
};

std::mutex active_multimodal_mutex;
std::shared_ptr<MultimodalRuntimeBundle> active_multimodal_runtimes;

// Drops in-memory multimodal sessions while keeping on-disk model files.
void release_active_multimodal_sessions() {
    std::shared_ptr<MultimodalRuntimeBundle> runtimes;
    {
        std::scoped_lock lock(active_multimodal_mutex);
        runtimes = active_multimodal_runtimes;
        active_multimodal_runtimes.reset();
    }
    if (runtimes) {
        runtimes->release();
    }
    std::scoped_lock progress_lock(multimodal_progress_mutex);
    multimodal_build_progress.models_resident = false;
}

bool active_multimodal_sessions_resident() {
    std::scoped_lock lock(active_multimodal_mutex);
    return active_multimodal_runtimes &&
           (active_multimodal_runtimes->ocr ||
            active_multimodal_runtimes->visual ||
            (active_multimodal_runtimes->vlm &&
             active_multimodal_runtimes->vlm->models_resident()) ||
            active_multimodal_runtimes->fusion);
}

void adopt_active_multimodal_runtimes(
    std::shared_ptr<MultimodalRuntimeBundle> runtimes) {
    std::scoped_lock lock(active_multimodal_mutex);
    active_multimodal_runtimes = std::move(runtimes);
}

struct CudaDeviceInventory {
    std::string name;
    std::uint64_t memory_mb = 0;
};

CudaDeviceInventory query_cuda_device_inventory() {
    const auto module = LoadLibraryW(L"nvcuda.dll");
    if (!module) {
        return {};
    }
    using CuInit = int(WINAPI*)(unsigned int);
    using CuDeviceGet = int(WINAPI*)(int*, int);
    using CuDeviceGetName = int(WINAPI*)(char*, int, int);
    using CuDeviceTotalMem = int(WINAPI*)(std::size_t*, int);
    const auto init = reinterpret_cast<CuInit>(GetProcAddress(module, "cuInit"));
    const auto get = reinterpret_cast<CuDeviceGet>(
        GetProcAddress(module, "cuDeviceGet"));
    const auto get_name = reinterpret_cast<CuDeviceGetName>(
        GetProcAddress(module, "cuDeviceGetName"));
    const auto get_memory = reinterpret_cast<CuDeviceTotalMem>(
        GetProcAddress(module, "cuDeviceTotalMem_v2"));
    CudaDeviceInventory result;
    int device = 0;
    std::array<char, 256> name{};
    std::size_t memory = 0;
    if (init && get && get_name && get_memory && init(0) == 0 &&
        get(&device, 0) == 0 &&
        get_name(name.data(), static_cast<int>(name.size()), device) == 0 &&
        get_memory(&memory, device) == 0) {
        result.name = name.data();
        result.memory_mb = static_cast<std::uint64_t>(memory / (1024 * 1024));
    }
    FreeLibrary(module);
    return result;
}

void update_multimodal_provider_diagnostics(
    const MultimodalRuntimeBundle& runtimes) {
    std::map<std::string, ohmymeme::RuntimeProviderDiagnostics> snapshot;
    if (runtimes.ocr) {
        snapshot["ocr_det"] =
            runtimes.ocr->detection_provider_diagnostics();
        snapshot["ocr_rec"] =
            runtimes.ocr->recognition_provider_diagnostics();
    }
    if (runtimes.visual) {
        snapshot["visual"] = runtimes.visual->provider_diagnostics();
    }
    if (runtimes.vlm) {
        snapshot["vlm"] = runtimes.vlm->provider_diagnostics();
    }
    if (runtimes.fusion) {
        snapshot["fusion"] = runtimes.fusion->provider_diagnostics();
    }
    std::scoped_lock lock(multimodal_progress_mutex);
    multimodal_provider_diagnostics = std::move(snapshot);
}

nlohmann::json semantic_document_json(
    const ohmymeme::SemanticDocument& document) {
    return {{"ocr_text", document.ocr_text},
            {"visual_description", document.visual_description},
            {"actions", document.actions},
            {"emotions", document.emotions},
            {"intents", document.intents},
            {"network_meaning", document.network_meaning},
            {"contexts", document.contexts},
             {"negative_contexts", document.negative_contexts},
             {"semantic_phrases", document.semantic_phrases},
             {"confidence", document.confidence}};
}

nlohmann::json perception_json(const ohmymeme::OcrResult& ocr,
                               const ohmymeme::VisualUnderstanding& visual) {
    nlohmann::json lines = nlohmann::json::array();
    for (const auto& line : ocr.lines) {
        lines.push_back({{"text", line.text},
                         {"confidence", line.confidence},
                         {"region", {line.region.left, line.region.top,
                                     line.region.right, line.region.bottom}}});
    }
    return {{"ocr_lines", std::move(lines)},
            {"ocr_confidence", ocr.confidence},
            {"visual_labels", visual.labels},
            {"visual_description", visual.description},
            {"visual_confidence", visual.confidence}};
}

std::pair<ohmymeme::OcrResult, ohmymeme::VisualUnderstanding>
parse_perception(const ohmymeme::MultimodalBuildWorkItem& item) {
    const auto value = nlohmann::json::parse(item.perception_json);
    ohmymeme::OcrResult ocr;
    ocr.confidence = value.value("ocr_confidence", 0.0F);
    for (const auto& line : value.value("ocr_lines", nlohmann::json::array())) {
        const auto region = line.value("region", std::vector<int>{});
        if (region.size() != 4) continue;
        ocr.lines.push_back({line.value("text", std::string()),
                             line.value("confidence", 0.0F),
                             {region[0], region[1], region[2], region[3]}});
    }
    ohmymeme::VisualUnderstanding visual;
    visual.labels = value.value("visual_labels", std::vector<std::string>{});
    visual.description = value.value("visual_description", std::string());
    visual.confidence = value.value("visual_confidence", 0.0F);
    visual.embedding = item.visual_values;
    return {std::move(ocr), std::move(visual)};
}

std::optional<std::pair<std::filesystem::path, std::filesystem::path>>
qwen_worker_paths() {
    int count = 0;
    LPWSTR* values = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!values) return std::nullopt;
    std::optional<std::pair<std::filesystem::path, std::filesystem::path>>
        result;
    for (int index = 1; index + 2 < count; ++index) {
        if (std::wstring_view(values[index]) == L"--qwen-worker") {
            result = std::make_pair(std::filesystem::path(values[index + 1]),
                                    std::filesystem::path(values[index + 2]));
            break;
        }
    }
    LocalFree(values);
    return result;
}

int run_qwen_worker() {
    const auto paths = qwen_worker_paths();
    if (!paths) return -1;
    nlohmann::json response;
    try {
        std::ifstream input(paths->first, std::ios::binary);
        if (!input) throw std::runtime_error("vlm_worker_input_missing");
        nlohmann::json request;
        input >> request;
        ohmymeme::MultimodalBuildWorkItem item;
        item.perception_json = request.at("perception").dump();
        const auto image = std::filesystem::path(
            widen(request.at("image").get<std::string>()));
        const auto model = std::filesystem::path(
            widen(request.at("model").get<std::string>()));
        auto [ocr, visual] = parse_perception(item);
        ohmymeme::QwenVlRuntime runtime({model});
        ohmymeme::SemanticDocument document;
        try {
            document = runtime.understand(image, ocr, visual);
        } catch (...) {
            runtime.release();
            throw;
        }
        runtime.release();
        response = {{"ok", true}, {"document", semantic_document_json(document)}};
    } catch (const std::exception& exception) {
        response = {{"ok", false},
                    {"error", ohmymeme::classify_vlm_runtime_error(
                                  exception.what())}};
    }
    std::ofstream output(paths->second, std::ios::binary | std::ios::trunc);
    if (!output) return 3;
    output << response.dump();
    return response.value("ok", false) ? 0 : 2;
}

std::wstring quote_command_argument(const std::filesystem::path& path) {
    return L"\"" + path.wstring() + L"\"";
}

ohmymeme::SemanticDocument run_qwen_in_worker(
    const std::filesystem::path& model, const std::filesystem::path& image,
    const ohmymeme::OcrResult& ocr,
    const ohmymeme::VisualUnderstanding& visual,
    const std::function<void()>& heartbeat) {
    const auto stem = L"ohmymeme-qwen-worker-" +
                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(GetTickCount64());
    const auto input_path = std::filesystem::temp_directory_path() /
                            std::filesystem::path(stem + L".input.json");
    const auto output_path = std::filesystem::temp_directory_path() /
                             std::filesystem::path(stem + L".output.json");
    const auto cleanup = [&] {
        std::error_code error;
        std::filesystem::remove(input_path, error);
        std::filesystem::remove(output_path, error);
    };
    try {
        {
            std::ofstream input(input_path, std::ios::binary | std::ios::trunc);
            if (!input) throw std::runtime_error("vlm_worker_input_create_failed");
            input << nlohmann::json{{"model", narrow(model.wstring())},
                                     {"image", narrow(image.wstring())},
                                    {"perception", perception_json(ocr, visual)}}.dump();
        }
        std::wstring command = quote_command_argument(
            executable_directory() / L"ohmymeme_native.exe");
        command += L" --qwen-worker " + quote_command_argument(input_path) +
                   L" " + quote_command_argument(output_path);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                            &process)) {
            throw std::runtime_error("vlm_worker_start_failed");
        }
        CloseHandle(process.hThread);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::minutes(45);
        auto next_heartbeat = std::chrono::steady_clock::now();
        auto next_resource_check = std::chrono::steady_clock::now();
        for (;;) {
            if (embedding_build_cancelled()) {
                TerminateProcess(process.hProcess, 1);
                WaitForSingleObject(process.hProcess, 5000);
                CloseHandle(process.hProcess);
                throw std::runtime_error("embedding_build_cancelled");
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                TerminateProcess(process.hProcess, 1);
                WaitForSingleObject(process.hProcess, 5000);
                CloseHandle(process.hProcess);
                throw std::runtime_error("vlm_resource_exhausted");
            }
            if (std::chrono::steady_clock::now() >= next_resource_check) {
                const auto snapshot =
                    ohmymeme::sample_suggestion_resource_snapshot();
                if (ohmymeme::suggestion_qwen_worker_gpu_exhausted(snapshot)) {
                    TerminateProcess(process.hProcess, 1);
                    WaitForSingleObject(process.hProcess, 5000);
                    CloseHandle(process.hProcess);
                    throw std::runtime_error("vlm_resource_exhausted");
                }
                next_resource_check = std::chrono::steady_clock::now() +
                                      std::chrono::seconds(1);
            }
            const auto result = WaitForSingleObject(process.hProcess, 250);
            if (result == WAIT_OBJECT_0) break;
            if (result == WAIT_FAILED) {
                CloseHandle(process.hProcess);
                throw std::runtime_error("vlm_worker_wait_failed");
            }
            if (std::chrono::steady_clock::now() >= next_heartbeat) {
                heartbeat();
                next_heartbeat = std::chrono::steady_clock::now() +
                                 std::chrono::seconds(5);
            }
        }
        DWORD exit_code = 0;
        if (!GetExitCodeProcess(process.hProcess, &exit_code)) {
            CloseHandle(process.hProcess);
            throw std::runtime_error("vlm_worker_exit_code_failed");
        }
        CloseHandle(process.hProcess);
        std::ifstream output(output_path, std::ios::binary);
        nlohmann::json response;
        if (!output) {
            if (exit_code != 0) {
                throw std::runtime_error("vlm_resource_exhausted");
            }
            throw std::runtime_error("vlm_worker_output_missing");
        }
        output >> response;
        if (exit_code != 0 || !response.value("ok", false)) {
            throw std::runtime_error(response.value("error", std::string("vlm_worker_failed")));
        }
        const auto document = parse_semantic_document(response.at("document").dump());
        cleanup();
        return document;
    } catch (...) {
        cleanup();
        throw;
    }
}

ohmymeme::SemanticDocument parse_semantic_document(const std::string& text) {
    const auto value = nlohmann::json::parse(text);
    ohmymeme::SemanticDocument result;
    result.ocr_text = value.value("ocr_text", std::string());
    result.visual_description =
        value.value("visual_description", std::string());
    result.actions = value.value("actions", std::vector<std::string>{});
    result.emotions = value.value("emotions", std::vector<std::string>{});
    result.intents = value.value("intents", std::vector<std::string>{});
    result.network_meaning = value.value("network_meaning", std::string());
    result.contexts = value.value("contexts", std::vector<std::string>{});
    result.negative_contexts =
        value.value("negative_contexts", std::vector<std::string>{});
    result.semantic_phrases =
        value.value("semantic_phrases", std::vector<std::string>{});
    result.confidence = value.value("confidence", 0.0F);
    return result;
}

ConfiguredMultimodalPipeline configure_multimodal_pipeline(
    const ohmymeme::ModelAssetRegistry& registry,
    const std::filesystem::path& model_directory) {
    constexpr std::string_view kLabelSha =
        "71fbe8056efb3a96b991f3b81c71fd4a092a893e95c26e0b64ecfb2dd8e3524f";
    auto runtimes = std::make_shared<MultimodalRuntimeBundle>();
    const auto multimodal = model_directory / L"multimodal";
    runtimes->ocr = std::make_unique<ohmymeme::OcrRuntime>(
        ohmymeme::OcrRuntimeContract{
            multimodal / L"ocr" / L"det" / L"inference.onnx",
            multimodal / L"ocr" / L"rec" / L"inference.onnx",
            multimodal / L"ocr" / L"rec" / L"inference.yml"});
    runtimes->visual = std::make_unique<ohmymeme::VisualRuntime>(
        ohmymeme::VisualRuntimeContract{
            multimodal / L"visual" / L"vision_model_int8.onnx",
            executable_directory() / L"resources" / L"models" /
                L"siglip2-network-labels.json",
            std::string(kLabelSha), 1152});
    runtimes->vlm = std::make_unique<ohmymeme::QwenVlRuntime>(
        ohmymeme::QwenVlRuntimeContract{multimodal / L"vlm"});
    runtimes->fusion = std::make_unique<ohmymeme::BgeM3Runtime>(
        ohmymeme::BgeM3RuntimeContract{
            multimodal / L"fusion" / L"model_int8.onnx",
            multimodal / L"fusion" / L"tokenizer.json", 1024, 512});

    ohmymeme::MemeUnderstandingProviders providers;
    providers.frames = [](const auto& path, std::size_t maximum_frames) {
        return ohmymeme::select_meme_key_frames(path, maximum_frames);
    };
    providers.ocr = [runtimes](const auto& path, const auto& frames) {
        if (!runtimes->ocr) {
            throw std::runtime_error("ocr_runtime_released");
        }
        return runtimes->ocr->recognize(path, frames);
    };
    providers.visual = [runtimes](const auto& path, const auto& frames) {
        if (!runtimes->visual) {
            throw std::runtime_error("visual_runtime_released");
        }
        return runtimes->visual->understand(path, frames);
    };
    providers.vlm = [runtimes](const auto& path, const auto& ocr,
                               const auto& visual) {
        if (!runtimes->vlm) {
            throw std::runtime_error("vlm_runtime_released");
        }
        return runtimes->vlm->understand(path, ocr, visual);
    };
    providers.fuse = [runtimes](const auto& ocr, const auto& visual,
                                const auto& detailed) {
        if (!runtimes->fusion) {
            throw std::runtime_error("fusion_runtime_released");
        }
        return runtimes->fusion->fuse(ocr, visual, detailed);
    };
    providers.release_models = [runtimes] { runtimes->release(); };
    providers.cancelled = [] { return embedding_build_cancel_requested.load(); };

    const auto provider = runtimes->ocr->execution_provider() + "+" +
                          runtimes->visual->execution_provider();
    update_multimodal_provider_diagnostics(*runtimes);
    return {std::make_unique<ohmymeme::MemeUnderstandingPipeline>(
                registry.pipeline_version, registry.model_contract,
                std::move(providers)),
            std::move(runtimes), provider};
}

bool stage_existing_multimodal_record(
    ohmymeme::MultimodalIndexStore& store, long long meme_id,
    const std::string& file_hash, const std::string& build_version) {
    constexpr std::array<std::string_view, 4> kNamespaces{
        "ocr", "visual", "context", "fused"};
    std::array<ohmymeme::MultimodalEmbeddingRecord, 4> records;
    for (std::size_t index = 0; index < kNamespaces.size(); ++index) {
        const auto record = store.get(meme_id, std::string(kNamespaces[index]));
        if (!record || record->file_hash != file_hash ||
            record->values.empty()) {
            return false;
        }
        records[index] = *record;
    }
    for (auto& record : records) {
        record.build_version = build_version;
        store.stage(record);
    }
    return true;
}

void stage_multimodal_result(ohmymeme::MultimodalIndexStore& store,
                             const ohmymeme::MemeUnderstandingRequest& request,
                             const std::string& build_version,
                             const ohmymeme::MemeUnderstandingResult& result) {
    const std::array<std::pair<std::string_view, const std::vector<float>*>, 4>
        vectors{{{"ocr", &result.vectors.ocr},
                 {"visual", &result.vectors.visual},
                 {"context", &result.vectors.context},
                 {"fused", &result.vectors.fused}}};
    for (const auto& [name_space, values] : vectors) {
        if (!values || values->empty()) {
            throw std::runtime_error("multimodal_namespace_missing");
        }
        store.stage({request.meme_id, request.file_hash, build_version,
                     std::string(name_space), *values});
    }
}

std::vector<long long> quality_query_multimodal(
    ohmymeme::MultimodalIndexStore& store,
    ohmymeme::BgeM3Runtime& fusion, const std::string& build_version,
    const std::wstring& phrase) {
    const auto query = fusion.embed(narrow(phrase));
    if (query.empty()) {
        return {};
    }
    std::vector<long long> ids;
    for (const auto& match : store.search_build(
             build_version, query, {"context", "fused"}, 5, 0.25F)) {
        ids.push_back(match.meme_id);
    }
    return ids;
}

void require_multimodal_quality_gate(
    ohmymeme::MultimodalIndexStore& store,
    ohmymeme::BgeM3Runtime& fusion, const std::string& candidate_version,
    const std::string& pipeline_version, const std::string& model_contract) {
    const auto active_version = store.active_version();
    const auto active_pipeline = store.active_pipeline_version();
    const auto active_contract = store.active_model_contract();
    if (active_version.empty()) {
        std::scoped_lock lock(multimodal_progress_mutex);
        multimodal_build_progress.quality_gate = "baseline_created";
        return;
    }
    if (active_pipeline == pipeline_version && active_contract == model_contract) {
        std::scoped_lock lock(multimodal_progress_mutex);
        multimodal_build_progress.quality_gate = "not_required";
        return;
    }
    const auto dataset = ohmymeme::load_suggestion_quality_dataset(
        data_path() / L"suggestion-quality-set.json");
    const auto baseline = ohmymeme::evaluate_suggestion_quality(
        dataset.samples, [&](const std::wstring& phrase) {
            return quality_query_multimodal(store, fusion, active_version,
                                            phrase);
        });
    const auto candidate = ohmymeme::evaluate_suggestion_quality(
        dataset.samples, [&](const std::wstring& phrase) {
            return quality_query_multimodal(store, fusion, candidate_version,
                                            phrase);
        });
    const auto decision =
        ohmymeme::decide_suggestion_quality(baseline, candidate);
    {
        std::scoped_lock lock(multimodal_progress_mutex);
        multimodal_build_progress.quality_gate = decision.reason;
        multimodal_build_progress.quality_dataset_version = dataset.version;
        multimodal_build_progress.recall_at_5 = candidate.recall_at_5;
        multimodal_build_progress.mean_reciprocal_rank =
            candidate.mean_reciprocal_rank;
        multimodal_build_progress.false_trigger_rate =
            candidate.false_trigger_rate;
    }
    if (!decision.accepted) {
        throw std::runtime_error(decision.reason);
    }
}

void rebuild_multimodal_suggestion_keywords(
    const std::string& model_contract) {
    if (!database) {
        return;
    }
    std::vector<ohmymeme::SuggestionKeywordRecord> records;
    for (const auto& row : database->embedding_sources()) {
        const auto meme_id = row.at("id").get<long long>();
        const auto document = database->suggestion_semantic_document(meme_id);
        if (!document || document->model_contract != model_contract ||
            !document->document.is_object()) {
            continue;
        }
        const auto confidence = (std::clamp)(document->confidence, 0.30, 1.0);
        const auto add = [&](const std::string& phrase, const char* intent,
                             const char* source) {
            if (!phrase.empty()) {
                records.push_back({meme_id, phrase, phrase, intent, source,
                                   confidence, model_contract});
            }
        };
        add(document->document.value("ocr_text", std::string()), "ocr",
            "dynamic");
        for (const auto* field : {"semantic_phrases", "contexts", "intents"}) {
            for (const auto& item :
                 document->document.value(field, nlohmann::json::array())) {
                if (item.is_string()) {
                    add(item.get<std::string>(), field,
                        std::string_view(field) == "contexts" ? "semantic"
                                                               : "dynamic");
                }
            }
        }
    }
    database->replace_suggestion_keywords(model_contract, records);
}

bool embedding_build_cancelled() {
    return embedding_build_cancel_requested.load();
}

void throw_if_embedding_build_cancelled() {
    if (embedding_build_cancelled()) {
        throw std::runtime_error("embedding_build_cancelled");
    }
}

ohmymeme::SuggestionBuildPolicy wait_for_embedding_build_slot(
    bool manual_full_rebuild) {
    for (;;) {
        throw_if_embedding_build_cancelled();
        const auto policy = ohmymeme::suggestion_build_policy(
            ohmymeme::sample_suggestion_build_environment(),
            manual_full_rebuild);
        {
            std::scoped_lock lock(multimodal_progress_mutex);
            multimodal_build_progress.build_load =
                ohmymeme::suggestion_build_load_name(policy.load);
        }
        if (policy.load != ohmymeme::SuggestionBuildLoad::paused) {
            return policy;
        }
        std::this_thread::sleep_for(policy.retry_delay);
    }
}

std::filesystem::path active_embedding_index_path() {
    const auto fallback = data_path() / L"suggestion-index.db";
    if (!database) {
        return fallback;
    }
    const auto filename = database->suggestion_index_meta("embedding_index_file");
    if (filename.empty() || filename.find_first_of("\\/") != std::string::npos ||
        filename.rfind("suggestion-index", 0) != 0) {
        return fallback;
    }
    return data_path() / std::filesystem::path(filename);
}

void copy_embedding_index_snapshot(const std::filesystem::path& source,
                                   const std::filesystem::path& destination) {
    std::error_code error;
    for (const auto& suffix : {L"", L"-wal", L"-shm"}) {
        std::filesystem::remove(
            std::filesystem::path(destination.wstring() + suffix), error);
    }
    if (!std::filesystem::is_regular_file(source)) {
        return;
    }
    {
        std::scoped_lock lock(embedding_mutex);
        if (embedding_index) {
            embedding_index->checkpoint();
        }
    }
    std::filesystem::copy_file(source, destination,
                               std::filesystem::copy_options::overwrite_existing,
                               error);
    if (error) {
        throw std::runtime_error("embedding_snapshot_copy_failed");
    }
}

void remove_embedding_index_files(const std::filesystem::path& path) {
    std::error_code error;
    for (const auto& suffix : {L"", L"-wal", L"-shm"}) {
        std::filesystem::remove(
            std::filesystem::path(path.wstring() + suffix), error);
    }
}

void load_active_embedding_index() {
    if (!database || !settings_store || runtime_text_index) {
        return;
    }
    const auto runtime_contract =
        ohmymeme::default_runtime_text_model_contract();
    const auto runtime_model_directory =
        data_path() / L"suggestion-model" / L"runtime-text";
    const auto packaged_directory = executable_directory() / L"resources" /
                                    L"models" / L"runtime_text";
    const auto runtime_index_path =
        data_path() / L"suggestion-runtime-text.db";
    if (!std::filesystem::is_regular_file(runtime_index_path) ||
        !ohmymeme::provision_runtime_text_model_assets(
            packaged_directory, runtime_model_directory, runtime_contract)) {
        return;
    }
    try {
        runtime_text_index = std::make_unique<ohmymeme::RuntimeTextIndex>(
            runtime_index_path, runtime_contract,
            ohmymeme::create_onnxruntime_text_embedding_callbacks(
                runtime_model_directory, runtime_contract));
    } catch (...) {
        runtime_text_index.reset();
    }
}

std::vector<long long> quality_query_index(
    const ohmymeme::EmbeddingIndex& index, const std::wstring& phrase) {
    constexpr float kMinimumSemanticScore = 0.25F;
    constexpr float kMaximumSemanticScoreGap = 0.08F;
    std::vector<long long> ids;
    const auto matches = index.search_text(phrase, 72, kMinimumSemanticScore);
    const auto highest = matches.empty() ? 0.0F : matches.front().score;
    for (const auto& match : matches) {
        if (match.score < highest - kMaximumSemanticScoreGap) {
            continue;
        }
        ids.push_back(match.meme_id);
        if (ids.size() == 5) {
            break;
        }
    }
    return ids;
}

void require_quality_gate_for_model_change(
    const ohmymeme::EmbeddingIndex& candidate,
    const std::string& pipeline_version, const std::string& model_contract) {
    if (!database) {
        return;
    }
    const auto active_pipeline =
        database->suggestion_index_meta("pipeline_version");
    const auto active_contract =
        database->suggestion_index_meta("model_contract");
    const auto active_model_id =
        database->suggestion_index_meta("model_id");
    const auto legacy_same_contract =
        active_pipeline.empty() && active_contract.empty() &&
        active_model_id == ohmymeme::default_embedding_model_contract().model_id;
    bool active_index_available = false;
    {
        std::scoped_lock lock(embedding_mutex);
        active_index_available = embedding_index != nullptr;
    }
    if (!active_index_available || legacy_same_contract ||
        (active_pipeline == pipeline_version &&
         active_contract == model_contract)) {
        std::scoped_lock lock(multimodal_progress_mutex);
        multimodal_build_progress.quality_gate = active_index_available
                                                     ? "not_required"
                                                     : "baseline_created";
        return;
    }

    const auto dataset_path = data_path() / L"suggestion-quality-set.json";
    const auto dataset =
        ohmymeme::load_suggestion_quality_dataset(dataset_path);
    {
        std::scoped_lock lock(embedding_mutex);
        if (!embedding_index) {
            throw std::runtime_error("quality_gate_active_index_missing");
        }
        const auto baseline = ohmymeme::evaluate_suggestion_quality(
            dataset.samples, [](const std::wstring& phrase) {
                return quality_query_index(*embedding_index, phrase);
            });
        const auto candidate_metrics = ohmymeme::evaluate_suggestion_quality(
            dataset.samples, [&candidate](const std::wstring& phrase) {
                return quality_query_index(candidate, phrase);
            });
        const auto decision = ohmymeme::decide_suggestion_quality(
            baseline, candidate_metrics);
        {
            std::scoped_lock progress_lock(multimodal_progress_mutex);
            multimodal_build_progress.quality_gate = decision.reason;
            multimodal_build_progress.quality_dataset_version = dataset.version;
            multimodal_build_progress.recall_at_5 =
                candidate_metrics.recall_at_5;
            multimodal_build_progress.mean_reciprocal_rank =
                candidate_metrics.mean_reciprocal_rank;
            multimodal_build_progress.false_trigger_rate =
                candidate_metrics.false_trigger_rate;
        }
        if (!decision.accepted) {
            throw std::runtime_error(decision.reason);
        }
    }
}

std::string index_build_stage_name(ohmymeme::IndexBuildStage stage) {
    switch (stage) {
        case ohmymeme::IndexBuildStage::downloading:
            return "downloading";
        case ohmymeme::IndexBuildStage::ocr:
            return "ocr";
        case ohmymeme::IndexBuildStage::visual_encoding:
            return "visual_encoding";
        case ohmymeme::IndexBuildStage::perception:
            return "perception";
        case ohmymeme::IndexBuildStage::complex_understanding:
            return "complex_understanding";
        case ohmymeme::IndexBuildStage::semantic_fusion:
            return "semantic_fusion";
        case ohmymeme::IndexBuildStage::waiting_for_resources:
            return "waiting_for_resources";
        case ohmymeme::IndexBuildStage::quality_gate:
            return "quality_gate";
        case ohmymeme::IndexBuildStage::publishing:
            return "publishing";
        case ohmymeme::IndexBuildStage::ready:
            return "ready";
        case ohmymeme::IndexBuildStage::cancelled:
            return "cancelled";
        case ohmymeme::IndexBuildStage::error:
            return "error";
        case ohmymeme::IndexBuildStage::idle:
        default:
            return "idle";
    }
}

void update_embedding_settings(const std::string& model_id,
                               const std::string& index_state) {
    if (settings_store) {
        settings_store->update({{"suggestion_model_id", model_id},
                                {"suggestion_index_state", index_state}});
    }
}

void refresh_dynamic_suggestion_vocabulary() {
    std::vector<ohmymeme::VocabularyEntry> entries;
    static const auto default_dictionary =
        ohmymeme::build_default_suggestion_dictionary();
    entries.reserve(default_dictionary.entries.size());
    for (const auto& entry : default_dictionary.entries) {
        entries.push_back(
            {entry.keyword, entry.intent, 0, entry.alias ? 0.90F : 0.95F});
    }
    if (database && database->suggestion_index_meta("state") == "ready") {
        for (const auto& record : database->suggestion_keywords()) {
            entries.push_back({widen(record.normalized_keyword),
                               widen(record.intent), record.meme_id,
                               static_cast<float>(record.confidence)});
        }
    }
    if (database) {
        for (const auto& item : database->suggestion_overrides()) {
            if (item.disabled) {
                continue;
            }
            for (const auto& phrase : item.trigger_phrases) {
                entries.push_back(
                    {widen(phrase), L"manual", item.meme_id, 1.0F});
            }
        }
        for (const auto& row : database->embedding_sources()) {
            const auto meme_id = row.at("id").get<long long>();
            const auto document =
                database->suggestion_semantic_document(meme_id);
            if (!document || !document->document.is_object()) {
                continue;
            }
            for (const auto& context : document->document.value(
                     "contexts", nlohmann::json::array())) {
                if (context.is_string()) {
                    entries.push_back({widen(context.get<std::string>()),
                                       L"semantic", meme_id, 0.85F});
                }
            }
        }
    }
    std::scoped_lock lock(suggestion_vocabulary_mutex);
    suggestion_vocabulary.replace(std::move(entries));
    suggestion_vocabulary_snapshot =
        std::make_shared<const std::vector<ohmymeme::VocabularyEntry>>(
            suggestion_vocabulary.entries());
}

std::vector<std::pair<long long, std::wstring>> runtime_text_documents() {
    std::map<long long, std::set<std::string>> phrases;
    if (!database) {
        return {};
    }
    for (const auto& keyword : database->suggestion_keywords()) {
        if (!keyword.normalized_keyword.empty()) {
            phrases[keyword.meme_id].insert(keyword.normalized_keyword);
        }
    }
    for (const auto& item : database->suggestion_overrides()) {
        if (item.disabled) {
            continue;
        }
        phrases[item.meme_id].insert(item.trigger_phrases.begin(),
                                     item.trigger_phrases.end());
        phrases[item.meme_id].insert(item.contexts.begin(), item.contexts.end());
    }
    for (const auto& row : database->embedding_sources()) {
        const auto meme_id = row.at("id").get<long long>();
        const auto document = database->suggestion_semantic_document(meme_id);
        if (!document || !document->document.is_object()) {
            continue;
        }
        for (const auto* field : {"semantic_phrases", "contexts"}) {
            for (const auto& phrase : document->document.value(
                     field, nlohmann::json::array())) {
                if (phrase.is_string() && !phrase.get<std::string>().empty()) {
                    phrases[meme_id].insert(phrase.get<std::string>());
                }
            }
        }
    }
    std::vector<std::pair<long long, std::wstring>> result;
    for (const auto& [meme_id, values] : phrases) {
        std::string combined;
        for (const auto& value : values) {
            if (value.empty()) {
                continue;
            }
            if (!combined.empty()) {
                combined.push_back(' ');
            }
            combined += value;
        }
        if (!combined.empty()) {
            result.emplace_back(meme_id, widen(combined));
        }
    }
    return result;
}

void rebuild_runtime_text_index() {
    const auto contract = ohmymeme::default_runtime_text_model_contract();
    const auto model_directory = data_path() / L"suggestion-model" /
                                 L"runtime-text";
    const auto packaged_directory = executable_directory() / L"resources" /
                                    L"models" / L"runtime_text";
    if (!ohmymeme::provision_runtime_text_model_assets(
            packaged_directory, model_directory, contract)) {
        throw std::runtime_error("runtime_text_asset_provision_failed");
    }
    auto candidate = std::make_unique<ohmymeme::RuntimeTextIndex>(
        data_path() / L"suggestion-runtime-text.db", contract,
        ohmymeme::create_onnxruntime_text_embedding_callbacks(model_directory,
                                                              contract));
    candidate->rebuild(runtime_text_documents());
    candidate->release_model_memory();
    std::scoped_lock lock(embedding_mutex);
    if (runtime_text_index) {
        runtime_text_index->release_model_memory();
    }
    runtime_text_index = std::move(candidate);
}

void build_dynamic_suggestion_keywords(
    const ohmymeme::EmbeddingIndex& index, const std::string& model_id) {
    if (!database) {
        return;
    }
    struct Seed {
        const wchar_t* phrase;
        const char* intent;
        const char* synonyms;
    };
    constexpr Seed seeds[] = {
        {L"谢谢", "thanks",
         "感谢\x1f多谢\x1f谢了\x1f谢啦\x1f谢咯\x1f蟹蟹\x1f辛苦啦\x1f辛苦了\x1f"
         "麻烦你了\x1f太感谢了\x1f感激不尽\x1f爱你哟"},
        {L"笑死", "laugh",
         "哈哈\x1f哈哈哈\x1f笑不活了\x1f笑死我了\x1f绷不住了\x1f笑疯了\x1f"
         "乐死我了\x1f好好笑\x1f绝了\x1f太逗了\x1f乐了"},
        {L"抱抱", "hug",
         "抱一下\x1f抱抱你\x1f给你抱抱\x1f摸摸\x1f摸摸头\x1f贴贴\x1f亲亲\x1f"
         "给你一个拥抱"},
        {L"别哭了", "comfort",
         "别哭\x1f不哭\x1f别难过\x1f没事的\x1f会好起来的\x1f安慰你\x1f心疼你\x1f"
         "坚持住\x1f都会过去的\x1f想开点\x1f别伤心"},
        {L"关心", "care",
         "担心你\x1f注意身体\x1f照顾好自己\x1f好好休息\x1f保重身体\x1f记得吃饭\x1f"
         "别熬夜\x1f多喝水\x1f早点休息"},
        {L"开心", "happy",
         "高兴\x1f太好了\x1f好耶\x1f芜湖\x1f起飞\x1f爽了\x1f爽歪歪\x1f绝绝子\x1f"
         "牛哇\x1f真棒\x1f太棒了\x1f美滋滋"},
        {L"难过", "sad",
         "伤心\x1f想哭\x1f好委屈\x1f破防了\x1f" "emo了\x1f我哭死\x1f泪目\x1f心碎\x1f"
         "难受\x1f不开心"},
        {L"收到", "confirmation",
         "明白\x1f好的\x1f可以\x1f行\x1f没问题\x1f知道了\x1f了解\x1f妥了\x1f安排\x1f"
         "OK\x1f好嘞\x1f欧克"},
        {L"你好", "greeting",
         "嗨\x1f哈喽\x1f早安\x1f早上好\x1f晚上好\x1f在吗\x1f好久不见\x1f你好呀"},
        {L"再见", "goodbye",
         "拜拜\x1f先走了\x1f回头聊\x1f下次见\x1f晚安\x1f晚安好梦\x1f溜了溜了\x1f"
         "撤了"},
        {L"真的吗", "question",
         "真的假的\x1f认真的吗\x1f什么情况\x1f怎么回事\x1f为什么\x1f啥情况\x1f"
         "你确定吗\x1f不会吧\x1f啊这"},
        {L"震惊", "surprise",
         "惊讶\x1f我去\x1f我靠\x1f卧槽\x1f天哪\x1f离谱\x1f不敢相信\x1f真的假的\x1f"
         "逆天\x1f惊呆了"},
        {L"无语", "silence",
         "沉默\x1f服了\x1f没话说\x1f一言难尽\x1f无话可说\x1f我真的会谢\x1f栓Q\x1f"
         "汗流浃背了"},
        {L"生气", "angry",
         "气死我了\x1f火大\x1f恼火\x1f受不了\x1f烦死了\x1f气炸了\x1f别惹我\x1f"
         "真下头"},
        {L"同意", "agreement",
         "赞同\x1f没错\x1f对对对\x1f确实\x1f说得对\x1f太真实了\x1f有道理\x1f"
         "支持\x1f加一\x1f+1"},
        {L"拒绝", "refusal",
         "不行\x1f不可以\x1f不要\x1f我不要\x1f算了吧\x1f达咩\x1f不接受\x1f婉拒了"},
        {L"对不起", "apology",
         "抱歉\x1f不好意思\x1f我的锅\x1f是我错了\x1f错了错了\x1f请原谅\x1f给你赔个不是"},
        {L"恭喜", "celebrate",
         "厉害\x1f太强了\x1f牛逼\x1f牛啊\x1f起飞\x1f赢麻了\x1f遥遥领先\x1fyyds\x1f"
         "封神了\x1f有东西"},
        {L"?", "question", "疑问\x1f困惑\x1f问号脸"},
        {L"!", "surprise", "惊讶\x1f震惊\x1f吃惊"},
        {L"...", "silence", "无语\x1f沉默\x1f尴尬"},
    };
    constexpr float kKeywordMatchThreshold = 0.30F;
    std::vector<ohmymeme::SuggestionKeywordRecord> records;
    for (const auto& seed : seeds) {
        std::string synonyms = narrow(seed.phrase);
        synonyms += '\x1f';
        synonyms += seed.synonyms;
        std::size_t start = 0;
        while (start <= synonyms.size()) {
            const auto end = synonyms.find('\x1f', start);
            const auto phrase = synonyms.substr(start, end - start);
            if (!phrase.empty()) {
                const auto matches = index.search_text(
                    widen(phrase), 24, kKeywordMatchThreshold);
                for (const auto& match : matches) {
                    if (match.score < kKeywordMatchThreshold) {
                        continue;
                    }
                    const auto row = database->get_by_id(match.meme_id);
                    if (row.is_null()) {
                        continue;
                    }
                    records.push_back({match.meme_id, phrase, phrase,
                                       seed.intent, "semantic",
                                       match.score, model_id});
                }
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    }
    database->replace_suggestion_keywords(model_id, records);
    database->set_suggestion_index_meta("state", "ready");
    database->set_suggestion_index_meta("model_id", model_id);
    database->set_suggestion_index_meta("keyword_version",
                                        kSuggestionKeywordVersion);
    refresh_dynamic_suggestion_vocabulary();
}

std::uint64_t model_role_bytes(
    const ohmymeme::ModelAssetRegistry& registry,
    const std::vector<std::string_view>& roles);

ohmymeme::SuggestionResourceSnapshot wait_for_build_resources(
    std::uint64_t model_bytes, bool cuda_phase,
    const std::string& build_version, const std::string& build_nonce,
    bool enforce_qwen_gpu_floor = false);

void heartbeat_multimodal_build(const std::string& build_version,
                                const std::string& build_nonce) {
    if (!multimodal_index_store || build_version.empty()) return;
    ohmymeme::IndexBuildProgress progress;
    {
        std::scoped_lock lock(multimodal_progress_mutex);
        progress = multimodal_build_progress;
    }
    multimodal_index_store->heartbeat(
        build_version, build_nonce,
        {index_build_stage_name(progress.stage), progress.phase_items_done,
         progress.phase_items_total, progress.qwen_required,
         progress.qwen_completed, progress.resource_state,
         progress.waiting_reason});
}

void wait_for_embedding_resource_signal() {
    std::unique_lock lock(embedding_resource_wait_mutex);
    const auto generation = embedding_resource_recheck_generation;
    embedding_resource_wait_changed.wait_for(
        lock, std::chrono::seconds(5), [&] {
            return embedding_build_cancel_requested.load() ||
                   embedding_resource_recheck_generation != generation;
        });
}

void require_embedding_source(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("embedding_source_missing");
    }
}

void start_embedding_preparation(bool rebuild = false) {
    if (!settings_store || !database || !embedding_model_manager) {
        return;
    }
    if (embedding_prepare_cleanup_running) {
        return;
    }
    const auto enabled =
        settings_store->get().value("smart_suggestion_enabled", false);
    if (!enabled) {
        embedding_model_manager->cancel();
        return;
    }
    if (!ohmymeme::should_start_suggestion_index_build(
            {rebuild, embedding_index_dirty.load(), true,
             settings_store->get().value("suggestion_index_state",
                                         std::string()),
             multimodal_index_store &&
                 !multimodal_index_store->active_version().empty(),
             static_cast<bool>(runtime_text_index),
             database->suggestion_index_meta("keyword_version") ==
                 kSuggestionKeywordVersion})) {
        return;
    }
    bool expected = false;
    if (!embedding_prepare_running.compare_exchange_strong(expected, true)) {
        return;
    }
    embedding_build_cancel_requested = false;
    runtime_release_controller.begin_build();
    embedding_items_done = 0;
    embedding_items_total = 0;
    {
        std::scoped_lock lock(multimodal_progress_mutex);
        multimodal_build_progress = {};
        multimodal_build_progress.stage = ohmymeme::IndexBuildStage::downloading;
        multimodal_build_progress.models_resident = true;
        multimodal_model_contract.clear();
        multimodal_provider_diagnostics.clear();
    }
    if (embedding_prepare_thread.joinable()) {
        embedding_prepare_thread.join();
    }
    embedding_prepare_thread = std::thread([rebuild] {
        const auto model_directory = data_path() / L"suggestion-model";
        const auto build_nonce = std::to_string(GetTickCount64());
        const auto multimodal_build_version = "multimodal-" + build_nonce;
        try {
            const auto asset_registry = publish_packaged_model_asset_registry();
            if (asset_registry.status !=
                ohmymeme::ModelAssetRegistryStatus::ready) {
                throw std::runtime_error(asset_registry.error);
            }
            const auto validation = provision_multimodal_model_assets(
                asset_registry.registry);
            if (validation.error == "MODEL_ASSET_DOWNLOAD_CANCELLED") {
                throw std::runtime_error("embedding_build_cancelled");
            }
            throw_if_embedding_build_cancelled();
            const auto available_providers =
                ohmymeme::available_execution_providers();
            const bool cuda_provider_available =
                std::find(available_providers.begin(), available_providers.end(),
                          "CUDAExecutionProvider") != available_providers.end();
            {
                std::scoped_lock lock(embedding_mutex);
                if (runtime_text_index) {
                    runtime_text_index->release_model_memory();
                }
            }
            wait_for_build_resources(
                model_role_bytes(asset_registry.registry, {"ocr", "visual"}),
                cuda_provider_available, {}, {});
            auto configured = configure_multimodal_pipeline(
                asset_registry.registry, model_directory);
            const bool providers_configured =
                configured.pipeline && configured.runtimes &&
                configured.runtimes->ocr && configured.runtimes->visual &&
                configured.runtimes->vlm && configured.runtimes->fusion;
            const auto build_plan = ohmymeme::plan_model_index_build(
                asset_registry.status, validation.status,
                providers_configured);
            if (!build_plan.build_multimodal) {
                throw std::runtime_error(build_plan.multimodal_status);
            }
            adopt_active_multimodal_runtimes(configured.runtimes);
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_model_contract =
                    asset_registry.registry.model_contract;
                multimodal_build_progress.error.clear();
                multimodal_build_progress.execution_provider =
                    configured.execution_provider;
                multimodal_build_progress.models_resident = true;
            }
            const auto sources = database->embedding_sources();
            std::vector<nlohmann::json> existing_sources;
            existing_sources.reserve(sources.size());
            for (const auto& row : sources) {
                const auto path = data_api_paths.cache /
                                  row.at("filename").get<std::string>();
                if (std::filesystem::is_regular_file(path)) {
                    existing_sources.push_back(row);
                }
            }
            embedding_items_total = existing_sources.size();
            const bool may_reuse_active =
                !rebuild &&
                multimodal_index_store->active_pipeline_version() ==
                    asset_registry.registry.pipeline_version &&
                multimodal_index_store->active_model_contract() ==
                    asset_registry.registry.model_contract;
            multimodal_index_store->begin_build(
                multimodal_build_version,
                asset_registry.registry.pipeline_version,
                asset_registry.registry.model_contract,
                existing_sources.size(), 4, build_nonce);
            update_embedding_settings(asset_registry.registry.model_contract,
                                      "building");
            std::size_t processed = 0;
            const auto started = std::chrono::steady_clock::now();
            std::set<long long> reused_ids;
            std::size_t perception_done = 0;
            std::size_t qwen_required = 0;
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::perception;
                multimodal_build_progress.phase_items_total =
                    existing_sources.size();
                multimodal_build_progress.phase_items_done = 0;
            }
            for (const auto& row : existing_sources) {
                const auto policy = wait_for_embedding_build_slot(rebuild);
                const auto path = data_api_paths.cache /
                                  row.at("filename").get<std::string>();
                const ohmymeme::MemeUnderstandingRequest request{
                    row.at("id").get<long long>(),
                    row.value("file_hash", std::string()), path, {},
                    row.value("is_animated", 0) != 0};
                {
                    std::scoped_lock lock(multimodal_progress_mutex);
                    multimodal_build_progress.current_file =
                        path.filename().string();
                }
                bool reused = may_reuse_active &&
                              stage_existing_multimodal_record(
                                  *multimodal_index_store, request.meme_id,
                                  request.file_hash,
                                  multimodal_build_version);
                if (!reused) {
                    require_embedding_source(path);
                    const auto frames = ohmymeme::select_meme_key_frames(path, 5);
                    const auto ocr = configured.runtimes->ocr->recognize(
                        path, frames.indices);
                    ohmymeme::VisualUnderstanding visual;
                    for (int visual_attempt = 0; visual_attempt < 3;
                         ++visual_attempt) {
                        try {
                            visual = configured.runtimes->visual->understand(
                                path, frames.indices);
                            break;
                        } catch (const std::exception&) {
                            if (configured.runtimes->visual
                                    ->execution_provider() == "cpu" ||
                                visual_attempt == 2) {
                                throw;
                            }
                            configured.runtimes->visual->force_cpu();
                        }
                    }
                    const auto requires_vlm =
                        ohmymeme::requires_complex_understanding(ocr, visual);
                    multimodal_index_store->stage_perception(
                        {multimodal_build_version, request.meme_id,
                         request.file_hash, perception_json(ocr, visual).dump(),
                         visual.embedding, requires_vlm});
                    if (requires_vlm) ++qwen_required;
                } else {
                    reused_ids.insert(request.meme_id);
                    ++processed;
                    embedding_items_done = processed;
                }
                ++perception_done;
                const auto elapsed = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - started);
                {
                    std::scoped_lock lock(multimodal_progress_mutex);
                    multimodal_build_progress.items_total =
                        existing_sources.size();
                    multimodal_build_progress.items_done = processed;
                    multimodal_build_progress.phase_items_done = perception_done;
                    multimodal_build_progress.qwen_required = qwen_required;
                    if (elapsed.count() > 0.0) {
                        multimodal_build_progress.items_per_minute =
                            processed * 60.0 / elapsed.count();
                    }
                }
                if (policy.inter_item_delay.count() > 0) {
                    std::this_thread::sleep_for(policy.inter_item_delay);
                }
                heartbeat_multimodal_build(multimodal_build_version,
                                           build_nonce);
            }
            update_multimodal_provider_diagnostics(*configured.runtimes);
            configured.runtimes->ocr.reset();
            configured.runtimes->visual.reset();
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::complex_understanding;
                multimodal_build_progress.phase_items_done = 0;
                multimodal_build_progress.phase_items_total = qwen_required;
                multimodal_build_progress.qwen_required = qwen_required;
            }
            if (qwen_required > 0) {
                wait_for_build_resources(
                    model_role_bytes(asset_registry.registry, {"vlm"}), true,
                    multimodal_build_version, build_nonce, true);
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::complex_understanding;
            }
            ohmymeme::SuggestionResourceRetryGate retry_gate;
            std::size_t qwen_completed = 0;
            for (const auto& row : existing_sources) {
                throw_if_embedding_build_cancelled();
                const auto meme_id = row.at("id").get<long long>();
                if (reused_ids.contains(meme_id)) continue;
                const auto item = multimodal_index_store->work_item(
                    multimodal_build_version, meme_id);
                if (!item || !item->requires_vlm) continue;
                const auto path = data_api_paths.cache /
                                  row.at("filename").get<std::string>();
                require_embedding_source(path);
                auto [ocr, visual] = parse_perception(*item);
                for (;;) {
                    throw_if_embedding_build_cancelled();
                    try {
                        auto detailed = run_qwen_in_worker(
                            model_directory / L"multimodal" / L"vlm", path,
                            ocr, visual, [&] {
                                heartbeat_multimodal_build(
                                    multimodal_build_version, build_nonce);
                            });
                        ohmymeme::complete_semantic_defaults(detailed, ocr,
                                                             visual);
                        multimodal_index_store->stage_vlm(
                            multimodal_build_version, meme_id,
                            semantic_document_json(detailed).dump());
                        ++qwen_completed;
                        retry_gate = {};
                        {
                            std::scoped_lock lock(multimodal_progress_mutex);
                            multimodal_build_progress.resource_retry_count = 0;
                        }
                        break;
                    } catch (const std::runtime_error& exception) {
                        if (std::string_view(exception.what()) !=
                            "vlm_resource_exhausted") {
                            throw;
                        }
                        configured.runtimes->vlm->release();
                        auto snapshot =
                            ohmymeme::sample_suggestion_resource_snapshot();
                        retry_gate =
                            ohmymeme::record_suggestion_resource_exhausted(
                                retry_gate, snapshot);
                        {
                            std::scoped_lock lock(multimodal_progress_mutex);
                            multimodal_build_progress.resource_state =
                                "retrying_qwen";
                            multimodal_build_progress.waiting_reason =
                                "vlm_resource_exhausted";
                            multimodal_build_progress.resource_retry_count =
                                retry_gate.consecutive_resource_exhausted;
                        }
                        while (retry_gate.blocked &&
                               !ohmymeme::suggestion_resource_retry_allowed(
                                   retry_gate, snapshot)) {
                            throw_if_embedding_build_cancelled();
                            heartbeat_multimodal_build(multimodal_build_version,
                                                       build_nonce);
                            wait_for_embedding_resource_signal();
                            snapshot =
                                ohmymeme::sample_suggestion_resource_snapshot();
                            const auto requirements =
                                ohmymeme::suggestion_build_resource_requirements(
                                    model_role_bytes(asset_registry.registry,
                                                     {"vlm"}),
                                    true);
                            {
                                std::scoped_lock lock(
                                    multimodal_progress_mutex);
                                multimodal_build_progress.commit_available_bytes =
                                    snapshot.commit_available_bytes;
                                multimodal_build_progress.commit_required_bytes =
                                    requirements.commit_required_bytes;
                                multimodal_build_progress.gpu_available_bytes =
                                    snapshot.gpu_available_bytes;
                                multimodal_build_progress.gpu_required_bytes =
                                    requirements.gpu_required_bytes;
                            }
                        }
                        wait_for_build_resources(
                            model_role_bytes(asset_registry.registry, {"vlm"}),
                            true, multimodal_build_version, build_nonce);
                    }
                }
                {
                    std::scoped_lock lock(multimodal_progress_mutex);
                    multimodal_build_progress.stage =
                        ohmymeme::IndexBuildStage::complex_understanding;
                    multimodal_build_progress.phase_items_done = qwen_completed;
                    multimodal_build_progress.qwen_completed = qwen_completed;
                    multimodal_build_progress.resource_state = "ready";
                    multimodal_build_progress.waiting_reason.clear();
                }
                configured.runtimes->vlm->release();
                heartbeat_multimodal_build(multimodal_build_version,
                                           build_nonce);
            }
            update_multimodal_provider_diagnostics(*configured.runtimes);
            configured.runtimes->vlm->release();
            configured.runtimes->vlm.reset();
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::semantic_fusion;
                multimodal_build_progress.phase_items_done = 0;
                multimodal_build_progress.phase_items_total =
                    existing_sources.size() - reused_ids.size();
            }
            wait_for_build_resources(
                model_role_bytes(asset_registry.registry, {"fusion"}),
                cuda_provider_available,
                multimodal_build_version, build_nonce);
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::semantic_fusion;
            }
            std::size_t fusion_done = 0;
            for (const auto& row : existing_sources) {
                throw_if_embedding_build_cancelled();
                const auto meme_id = row.at("id").get<long long>();
                if (reused_ids.contains(meme_id)) continue;
                const auto item = multimodal_index_store->work_item(
                    multimodal_build_version, meme_id);
                if (!item || (item->requires_vlm && !item->vlm_completed)) {
                    throw std::runtime_error("vlm_contract_incomplete");
                }
                const auto path = data_api_paths.cache /
                                  row.at("filename").get<std::string>();
                require_embedding_source(path);
                const ohmymeme::MemeUnderstandingRequest request{
                    meme_id, row.value("file_hash", std::string()), path, {},
                    row.value("is_animated", 0) != 0};
                auto [ocr, visual] = parse_perception(*item);
                auto detailed = item->requires_vlm
                                    ? parse_semantic_document(item->vlm_json)
                                    : ohmymeme::SemanticDocument{};
                ohmymeme::complete_semantic_defaults(detailed, ocr, visual);
                const auto fusion =
                    configured.runtimes->fusion->fuse(ocr, visual, detailed);
                ohmymeme::MemeUnderstandingResult result;
                result.ok = true;
                result.document = fusion.document;
                result.vectors.ocr = fusion.ocr_embedding;
                result.vectors.visual = visual.embedding;
                result.vectors.context = fusion.document.context_embedding;
                result.vectors.fused = fusion.document.fused_embedding;
                stage_multimodal_result(*multimodal_index_store, request,
                                        multimodal_build_version, result);
                multimodal_index_store->stage_fusion_complete(
                    multimodal_build_version, request.meme_id);
                database->upsert_suggestion_semantic_document(
                    {request.meme_id, request.file_hash,
                     asset_registry.registry.pipeline_version,
                     asset_registry.registry.model_contract,
                     semantic_document_json(result.document),
                     result.document.confidence, {}});
                ++processed;
                ++fusion_done;
                embedding_items_done = processed;
                {
                    std::scoped_lock lock(multimodal_progress_mutex);
                    multimodal_build_progress.items_done = processed;
                    multimodal_build_progress.phase_items_done = fusion_done;
                }
                heartbeat_multimodal_build(multimodal_build_version,
                                           build_nonce);
            }
            throw_if_embedding_build_cancelled();
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::quality_gate;
            }
            throw_if_embedding_build_cancelled();
            if (!configured.runtimes || !configured.runtimes->fusion) {
                throw std::runtime_error("embedding_build_cancelled");
            }
            require_multimodal_quality_gate(
                *multimodal_index_store, *configured.runtimes->fusion,
                multimodal_build_version,
                asset_registry.registry.pipeline_version,
                asset_registry.registry.model_contract);
            update_multimodal_provider_diagnostics(*configured.runtimes);
            configured.runtimes->fusion->release();
            configured.runtimes->fusion.reset();
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::publishing;
            }
            heartbeat_multimodal_build(multimodal_build_version, build_nonce);
            if (!multimodal_index_store->publish(multimodal_build_version)) {
                throw std::runtime_error("multimodal_publish_incomplete");
            }
            multimodal_active_version = multimodal_build_version;
            database->set_suggestion_index_meta(
                "pipeline_version", asset_registry.registry.pipeline_version);
            database->set_suggestion_index_meta(
                "model_contract", asset_registry.registry.model_contract);
            database->set_suggestion_index_meta(
                "model_id", asset_registry.registry.model_contract);
            database->set_suggestion_index_meta("state", "ready");
            database->set_suggestion_index_meta("keyword_version",
                                                kSuggestionKeywordVersion);
            rebuild_multimodal_suggestion_keywords(
                asset_registry.registry.model_contract);
            refresh_dynamic_suggestion_vocabulary();
            rebuild_runtime_text_index();
            embedding_index_dirty = false;
            update_embedding_settings(asset_registry.registry.model_contract,
                                      "ready");
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::ready;
                multimodal_build_progress.models_resident = false;
                multimodal_build_progress.current_file.clear();
            }
        } catch (const std::exception& exception) {
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                const bool cancelled = std::string_view(exception.what()) ==
                                       "embedding_build_cancelled";
                multimodal_build_progress.stage = cancelled
                                                    ? ohmymeme::IndexBuildStage::cancelled
                                                    : ohmymeme::IndexBuildStage::error;
                if (!cancelled) {
                    ++multimodal_build_progress.failures;
                    multimodal_build_progress.error = exception.what();
                    if (std::string_view(exception.what()).starts_with(
                            "quality_")) {
                        multimodal_build_progress.quality_gate =
                            exception.what();
                    }
                }
                multimodal_build_progress.models_resident = false;
                multimodal_build_progress.current_file.clear();
            }
            if (multimodal_index_store && !multimodal_build_version.empty()) {
                if (embedding_build_cancelled()) {
                    multimodal_index_store->cancel_build(
                        multimodal_build_version);
                } else {
                    multimodal_index_store->fail_build(
                        multimodal_build_version, exception.what());
                }
            }
            update_embedding_settings(
                database ? database->suggestion_index_meta("model_id")
                         : std::string(),
                embedding_build_cancelled() ? "cancelled" : "error");
        } catch (...) {
            {
                std::scoped_lock lock(multimodal_progress_mutex);
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::error;
                ++multimodal_build_progress.failures;
                multimodal_build_progress.error = "embedding_build_failed";
                multimodal_build_progress.models_resident = false;
                multimodal_build_progress.current_file.clear();
            }
            if (multimodal_index_store && !multimodal_build_version.empty()) {
                multimodal_index_store->fail_build(multimodal_build_version,
                                                   "embedding_build_failed");
            }
            update_embedding_settings("", "error");
        }
        ohmymeme::finish_suggestion_build(
            embedding_prepare_running, embedding_prepare_cleanup_running,
            runtime_release_controller,
            [] { release_active_multimodal_sessions(); });
    });
}

std::uint64_t model_role_bytes(
    const ohmymeme::ModelAssetRegistry& registry,
    const std::vector<std::string_view>& roles) {
    std::uint64_t total = 0;
    for (const auto& model : registry.models) {
        if (std::find(roles.begin(), roles.end(), model.role) == roles.end()) {
            continue;
        }
        for (const auto& file : model.files) {
            const auto maximum = (std::numeric_limits<std::uint64_t>::max)();
            total = total > maximum - file.size ? maximum : total + file.size;
        }
    }
    return total;
}

ohmymeme::SuggestionResourceSnapshot wait_for_build_resources(
    std::uint64_t model_bytes, bool cuda_phase,
    const std::string& build_version, const std::string& build_nonce,
    bool enforce_qwen_gpu_floor) {
    const auto requirements =
        ohmymeme::suggestion_build_resource_requirements(model_bytes,
                                                         cuda_phase);
    for (;;) {
        throw_if_embedding_build_cancelled();
        const auto snapshot = ohmymeme::sample_suggestion_resource_snapshot();
        auto decision = ohmymeme::suggestion_build_resource_decision(
            snapshot, requirements);
        // The scheduler requirement already accounts for the model peak and
        // desktop reserve. Do not apply a fixed absolute floor: on a 10 GiB
        // adapter, Windows and other applications legitimately consume part
        // of the budget before a build starts.
        if (enforce_qwen_gpu_floor && !snapshot.gpu_available) {
            decision = ohmymeme::SuggestionResourceDecision::waiting_for_gpu;
        }
        {
            std::scoped_lock lock(multimodal_progress_mutex);
            multimodal_build_progress.commit_available_bytes =
                snapshot.commit_available_bytes;
            multimodal_build_progress.commit_required_bytes =
                requirements.commit_required_bytes;
            multimodal_build_progress.gpu_available_bytes =
                snapshot.gpu_available_bytes;
            multimodal_build_progress.gpu_required_bytes =
                requirements.gpu_required_bytes;
            if (decision == ohmymeme::SuggestionResourceDecision::ready) {
                multimodal_build_progress.resource_state = "ready";
                multimodal_build_progress.waiting_reason.clear();
            } else {
                multimodal_build_progress.stage =
                    ohmymeme::IndexBuildStage::waiting_for_resources;
                multimodal_build_progress.resource_state =
                    decision ==
                            ohmymeme::SuggestionResourceDecision::waiting_for_commit
                        ? "waiting_for_commit"
                        : "waiting_for_gpu";
                multimodal_build_progress.waiting_reason =
                    multimodal_build_progress.resource_state;
            }
        }
        heartbeat_multimodal_build(build_version, build_nonce);
        if (decision == ohmymeme::SuggestionResourceDecision::ready) {
            return snapshot;
        }
        wait_for_embedding_resource_signal();
    }
}

void mark_embedding_index_dirty() {
    embedding_index_dirty = true;
    start_embedding_preparation();
}

void enqueue_suggestion_query(const ohmymeme::TextSnapshot& snapshot) {
    {
        std::scoped_lock lock(suggestion_query_mutex);
        suggestion_query_pending = snapshot;
    }
    suggestion_query_changed.notify_one();
}

void start_suggestion_query_worker() {
    suggestion_query_stopping = false;
    suggestion_query_thread = std::thread([] {
        for (;;) {
            ohmymeme::TextSnapshot snapshot;
            {
                std::unique_lock lock(suggestion_query_mutex);
                if (!suggestion_query_changed.wait_for(
                        lock, std::chrono::seconds(30), [] {
                            return suggestion_query_stopping ||
                                   suggestion_query_pending.has_value();
                        })) {
                    lock.unlock();
                    std::scoped_lock embedding_lock(embedding_mutex);
                    if (runtime_text_index) {
                        runtime_text_index->release_model_memory();
                    }
                    continue;
                }
                if (suggestion_query_stopping) {
                    return;
                }
                snapshot = std::move(*suggestion_query_pending);
                suggestion_query_pending.reset();
            }
            auto result = std::make_unique<SuggestionQueryResult>();
            result->snapshot = snapshot;
            result->recommendations =
                recommendation_service
                    ? recommendation_service->recommend(narrow(snapshot.text))
                    : std::vector<ohmymeme::Recommendation>{};
            if (result->recommendations.empty()) {
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::recall_empty);
            }
            ohmymeme::write_diagnostic_log(
                "suggestion_query",
                "completed revision=" + std::to_string(snapshot.revision) +
                    " count=" +
                    std::to_string(result->recommendations.size()));
            if (!main_context || !main_context->window ||
                !PostMessageW(main_context->window, kSuggestionResultsMessage,
                              0, reinterpret_cast<LPARAM>(result.get()))) {
                ohmymeme::write_diagnostic_log("suggestion_query",
                                               "post_failed");
                continue;
            }
            result.release();
        }
    });
}

void stop_suggestion_query_worker() {
    {
        std::scoped_lock lock(suggestion_query_mutex);
        suggestion_query_stopping = true;
        suggestion_query_pending.reset();
    }
    suggestion_query_changed.notify_all();
    if (suggestion_query_thread.joinable()) {
        suggestion_query_thread.join();
    }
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

BOOL CALLBACK show_existing_instance_window(HWND window, LPARAM) {
    wchar_t class_name[64]{};
    if (GetClassNameW(window, class_name,
                      static_cast<int>(std::size(class_name))) > 0 &&
        _wcsicmp(class_name, kWindowClass) == 0) {
        PostMessageW(window, kShowExistingInstanceMessage, 0, 0);
    }
    return TRUE;
}

void notify_existing_instance() {
    EnumWindows(show_existing_instance_window, 0);
}

void show_main_window() {
    if (!main_context || main_context->window == nullptr) {
        return;
    }
    ShowWindow(main_context->window, SW_SHOWNORMAL);
    ohmymeme::set_suggestion_ui_visible(true);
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
        ohmymeme::set_suggestion_ui_visible(
            settings_context && settings_context->window &&
            IsWindowVisible(settings_context->window));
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
        mark_embedding_index_dirty();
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

void notify_webui_visibility(WindowContext& context, bool visible) {
    if (!context.webview) {
        return;
    }
    const auto script = visible
                            ? L"if (typeof onNativeWindowVisibilityChanged === "
                              L"'function') { "
                              L"onNativeWindowVisibilityChanged(true); }"
                            : L"if (typeof onNativeWindowVisibilityChanged === "
                              L"'function') { "
                              L"onNativeWindowVisibilityChanged(false); }";
    context.webview->ExecuteScript(script, nullptr);
}

void bind_window_methods(WindowContext& context) {
    ohmymeme::WindowApiCallbacks callbacks;
    callbacks.hide = [&context] {
        notify_webui_visibility(context, false);
        ShowWindow(context.window, SW_HIDE);
        ohmymeme::set_suggestion_ui_visible(
            (main_context && main_context->window &&
             IsWindowVisible(main_context->window)) ||
            (settings_context && settings_context->window &&
             IsWindowVisible(settings_context->window)));
    };
    callbacks.open_settings = [] { show_settings_window(); };
    callbacks.close_settings = [&context] {
        notify_webui_visibility(context, false);
        ShowWindow(context.window, SW_HIDE);
        ohmymeme::set_suggestion_ui_visible(
            main_context && main_context->window &&
            IsWindowVisible(main_context->window));
    };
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
    ohmymeme::DataApiCallbacks data_callbacks;
    data_callbacks.meme_deleted = [](long long id) {
        std::scoped_lock lock(embedding_mutex);
        if (embedding_index) {
            embedding_index->remove(id);
        }
    };
    data_callbacks.suggestion_metadata_changed = [] {
        refresh_dynamic_suggestion_vocabulary();
    };
    ohmymeme::bind_data_api(context.bridge, *database, *settings_store,
                            data_api_paths, data_callbacks);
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
    input_callbacks.memes_changed = [] { mark_embedding_index_dirty(); };
    ohmymeme::bind_input_api(context.bridge, *database, data_api_paths.cache,
                             data_api_paths.manifest, input_callbacks, true,
                             current_import_options());
    ohmymeme::NetworkApiCallbacks network_callbacks;
    network_callbacks.memes_changed = [] { mark_embedding_index_dirty(); };
    ohmymeme::bind_network_api(context.bridge, *database, *settings_store,
                               data_api_paths.cache, data_api_paths.manifest,
                               network_callbacks, true);
    ohmymeme::SyncApiCallbacks sync_callbacks;
    sync_callbacks.refresh_main = [] {
        mark_embedding_index_dirty();
        if (main_context && main_context->window != nullptr) {
            PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
        }
    };
    ohmymeme::bind_sync_api(context.bridge, *sync_service, true, false,
                            sync_callbacks);
    ohmymeme::ClipboardOutputCallbacks clipboard_callbacks;
    clipboard_callbacks.write = [&context](const auto& payload) {
        return ohmymeme::write_clipboard_payload(
            payload, reinterpret_cast<std::uintptr_t>(context.window));
    };
    clipboard_callbacks.hide = [&context] {
        notify_webui_visibility(context, false);
        ShowWindow(context.window, SW_HIDE);
        ohmymeme::set_suggestion_ui_visible(
            (main_context && main_context->window &&
             IsWindowVisible(main_context->window)) ||
            (settings_context && settings_context->window &&
             IsWindowVisible(settings_context->window)));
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
        notify_webui_visibility(context, false);
        ShowWindow(context.window, SW_HIDE);
        ohmymeme::set_suggestion_ui_visible(
            (main_context && main_context->window &&
             IsWindowVisible(main_context->window)) ||
            (settings_context && settings_context->window &&
             IsWindowVisible(settings_context->window)));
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
    callbacks.get_suggestion_model_progress = [] {
        const auto progress = embedding_model_manager
                                  ? embedding_model_manager->progress()
                                  : ohmymeme::EmbeddingProvisionProgress{};
        ohmymeme::ModelAssetProvisionProgress asset_progress;
        {
            std::scoped_lock lock(model_asset_mutex);
            if (model_asset_provisioner) {
                asset_progress = model_asset_provisioner->progress();
            }
        }
        auto status = embedding_status_name(progress.status);
        if (asset_progress.status ==
                ohmymeme::ModelAssetProvisionStatus::downloading ||
            asset_progress.status ==
                ohmymeme::ModelAssetProvisionStatus::validating ||
            asset_progress.status ==
                ohmymeme::ModelAssetProvisionStatus::error ||
            asset_progress.status ==
                ohmymeme::ModelAssetProvisionStatus::cancelled) {
            status = model_asset_provision_status_name(asset_progress.status);
        }
        const auto database_index_state =
            database ? database->suggestion_index_meta("state") : std::string();
        if (embedding_prepare_running &&
            (status == "not_ready" || status == "ready")) {
            status = "building";
        }
        const auto model_directory = data_path() / L"suggestion-model";
        ohmymeme::ModelAssetRegistryResult asset_registry;
        {
            std::scoped_lock lock(model_asset_status_mutex);
            asset_registry = model_asset_registry_snapshot;
        }
        std::string model_asset_status = asset_registry.error;
        std::string configured_multimodal_contract;
        std::uint64_t model_asset_bytes = 0;
        if (asset_registry.status ==
            ohmymeme::ModelAssetRegistryStatus::ready) {
            const auto validation = model_asset_validation_cache.snapshot();
            model_asset_status = validation.error.empty()
                                     ? "ready"
                                     : validation.error;
            if (validation.status ==
                ohmymeme::ModelAssetValidationStatus::ready) {
                configured_multimodal_contract =
                    asset_registry.registry.model_contract;
            }
            model_asset_bytes = asset_registry.registry.total_declared_size;
        }
        if (asset_registry.status ==
                ohmymeme::ModelAssetRegistryStatus::ready &&
            multimodal_assets_ready.load()) {
            model_asset_status = "ready";
        }
        const auto runtime_text_contract =
            ohmymeme::default_runtime_text_model_contract();
        const auto runtime_text_directory = model_directory / L"runtime-text";
        const bool runtime_text_installed =
            ohmymeme::validate_runtime_text_model_assets(
                runtime_text_directory, runtime_text_contract) ==
            ohmymeme::EmbeddingModelStatus::ready;
        static const auto default_dictionary =
            ohmymeme::build_default_suggestion_dictionary();
        std::size_t dynamic_count = 0;
        std::size_t manual_count = 0;
        std::size_t semantic_count = 0;
        if (database) {
            dynamic_count = database->suggestion_keywords().size();
            manual_count = database->suggestion_overrides().size();
            semantic_count = database->suggestion_semantic_document_count();
        }
        const auto active_client = suggestion_activity_monitor.client();
        const auto diagnostics = suggestion_diagnostics.snapshot();
        const auto active_client_name =
            active_client == ohmymeme::InputClientKind::qq
                ? "qq"
                : (active_client == ohmymeme::InputClientKind::wechat
                       ? "wechat"
                       : "none");
        std::string execution_provider = "cpu";
        bool models_resident = active_multimodal_sessions_resident();
        bool runtime_text_resident = false;
        std::size_t runtime_text_indexed = 0;
        std::string runtime_text_provider = "cpu";
        ohmymeme::RuntimeProviderDiagnostics runtime_text_diagnostics{
            "cpu", {}, {}};
        {
            std::scoped_lock lock(embedding_mutex);
            if (embedding_index) {
                execution_provider = embedding_index->execution_provider();
            }
            if (runtime_text_index) {
                execution_provider = runtime_text_index->execution_provider();
                runtime_text_provider = execution_provider;
                runtime_text_diagnostics =
                    runtime_text_index->provider_diagnostics();
                runtime_text_resident =
                    runtime_text_index->model_memory_resident();
                runtime_text_indexed = runtime_text_index->size();
            }
        }
        ohmymeme::IndexBuildProgress multimodal_progress;
        std::string multimodal_contract;
        std::string multimodal_version;
        std::map<std::string, ohmymeme::RuntimeProviderDiagnostics>
            provider_diagnostics;
        {
            std::scoped_lock progress_lock(multimodal_progress_mutex);
            multimodal_progress = multimodal_build_progress;
            multimodal_contract = multimodal_model_contract;
            multimodal_version = multimodal_active_version;
            provider_diagnostics = multimodal_provider_diagnostics;
        }
        const auto published_multimodal_contract = multimodal_index_store
                                                       ? multimodal_index_store
                                                             ->active_model_contract()
                                                       : std::string();
        const auto database_candidate_state = multimodal_index_store
                                                  ? multimodal_index_store
                                                        ->latest_build_status()
                                                  : std::string();
        const bool model_installed = model_asset_status == "ready";
        const auto model_id = !published_multimodal_contract.empty()
                                  ? published_multimodal_contract
                              : !configured_multimodal_contract.empty()
                                  ? configured_multimodal_contract
                                  : multimodal_contract;
        if (!multimodal_progress.execution_provider.empty()) {
            execution_provider = multimodal_progress.execution_provider;
        }
        models_resident = models_resident || multimodal_progress.models_resident;
        std::string asset_state = "absent";
        if (asset_progress.status ==
            ohmymeme::ModelAssetProvisionStatus::downloading) {
            asset_state = "downloading";
        } else if (asset_progress.status ==
                   ohmymeme::ModelAssetProvisionStatus::validating) {
            asset_state = "validating";
        } else if (model_asset_status == "ready") {
            asset_state = "ready";
        } else if (!model_asset_status.empty() &&
                   model_asset_status != "MODEL_ASSET_NOT_CONFIGURED") {
            asset_state = "error";
        }
        const auto build_stage = index_build_stage_name(multimodal_progress.stage);
        std::string session_state = "unloaded";
        if (runtime_release_controller.release_pending()) {
            session_state = "releasing";
        } else if (embedding_prepare_running && models_resident) {
            session_state = "inferencing";
        } else if (embedding_prepare_running) {
            session_state = "loading";
        } else if (models_resident || runtime_text_resident) {
            session_state = "resident";
        }
        std::string candidate_state = "none";
        std::string state_source = "database";
        if (embedding_prepare_running) {
            candidate_state = "building";
            state_source = "task";
        } else if (database_candidate_state == "building") {
            candidate_state = "interrupted";
        } else if (database_candidate_state == "interrupted" ||
                   database_candidate_state == "failed" ||
                   database_candidate_state == "ready" ||
                   database_candidate_state == "cancelled") {
            candidate_state = database_candidate_state;
        }
        const auto published_state =
            published_multimodal_contract.empty() ? "not_ready" : "ready";
        const auto index_state = candidate_state == "building"
                                     ? "building"
                                 : published_state == std::string_view("ready")
                                     ? "ready"
                                 : candidate_state == "failed" ||
                                           candidate_state == "interrupted"
                                     ? candidate_state
                                     : "not_ready";
        const auto items_total = multimodal_progress.items_total > 0
                                     ? multimodal_progress.items_total
                                     : embedding_items_total.load();
        const auto items_done = multimodal_progress.items_total > 0
                                    ? multimodal_progress.items_done
                                    : embedding_items_done.load();
        const auto remaining = items_total > items_done ? items_total - items_done : 0;
        nlohmann::json provider_by_stage = nlohmann::json::object();
        nlohmann::json provider_fallbacks = nlohmann::json::array();
        std::string provider_error;
        for (const auto& [stage, provider_state] : provider_diagnostics) {
            provider_by_stage[stage] = provider_state.provider;
            for (const auto& fallback : provider_state.fallbacks) {
                provider_fallbacks.push_back(
                    {{"stage", stage}, {"reason", fallback}});
            }
            if (provider_error.empty() && !provider_state.error.empty()) {
                provider_error = stage + ":" + provider_state.error;
            }
        }
        provider_by_stage["runtime_text"] = runtime_text_provider;
        for (const auto& fallback : runtime_text_diagnostics.fallbacks) {
            provider_fallbacks.push_back(
                {{"stage", "runtime_text"}, {"reason", fallback}});
        }
        if (provider_error.empty() &&
            !runtime_text_diagnostics.error.empty()) {
            provider_error =
                "runtime_text:" + runtime_text_diagnostics.error;
        }
        static const auto provider_inventory =
            ohmymeme::available_execution_providers();
        static const auto cuda_device = query_cuda_device_inventory();
        return nlohmann::json{{"status", status},
                               {"index_state", index_state},
                               {"asset_state", asset_state},
                               {"session_state", session_state},
                               {"candidate_state", candidate_state},
                               {"published_state", published_state},
                               {"state_source", state_source},
                              {"model_installed", model_installed},
                               {"model_id", model_id},
                              {"runtime_text_model_id",
                               runtime_text_contract.model_id},
                              {"runtime_text_installed",
                               runtime_text_installed},
                              {"runtime_text_indexed", runtime_text_indexed},
                              {"runtime_text_resident", runtime_text_resident},
                              {"runtime_text_provider", runtime_text_provider},
                              {"model_asset_status", model_asset_status},
                              {"model_asset_bytes", model_asset_bytes},
                              {"configured_multimodal_contract",
                               configured_multimodal_contract},
                              {"items_done", items_done},
                              {"items_total", items_total},
                              {"remaining", remaining},
                              {"items_per_minute",
                               multimodal_progress.items_per_minute},
                              {"bytes_done",
                               asset_progress.bytes_total > 0
                                   ? asset_progress.bytes_done
                                   : progress.bytes_done},
                              {"bytes_total",
                               asset_progress.bytes_total > 0
                                   ? asset_progress.bytes_total
                                   : progress.bytes_total},
                               {"current_file", !multimodal_progress.current_file.empty()
                                                    ? multimodal_progress.current_file
                                                    : (!asset_progress.current_file.empty()
                                                           ? asset_progress.current_file
                                                           : progress.current_file)},
                               {"error", !multimodal_progress.error.empty()
                                             ? multimodal_progress.error
                                             : (!asset_progress.error.empty()
                                                    ? asset_progress.error
                                                    : progress.error)},
                               {"build_stage", build_stage},
                               {"resource_state",
                                multimodal_progress.resource_state},
                               {"phase_items_done",
                                multimodal_progress.phase_items_done},
                               {"phase_items_total",
                                multimodal_progress.phase_items_total},
                               {"qwen_required",
                                multimodal_progress.qwen_required},
                               {"qwen_completed",
                                multimodal_progress.qwen_completed},
                               {"commit_available_bytes",
                                multimodal_progress.commit_available_bytes},
                               {"commit_required_bytes",
                                multimodal_progress.commit_required_bytes},
                               {"gpu_available_bytes",
                                multimodal_progress.gpu_available_bytes},
                               {"gpu_required_bytes",
                                multimodal_progress.gpu_required_bytes},
                               {"resource_retry_count",
                                multimodal_progress.resource_retry_count},
                               {"waiting_reason",
                                multimodal_progress.waiting_reason},
                               {"build_load", multimodal_progress.build_load},
                               {"execution_provider", execution_provider},
                               {"provider_inventory", provider_inventory},
                               {"provider_by_stage", provider_by_stage},
                               {"provider_fallbacks", provider_fallbacks},
                               {"provider_error", provider_error},
                               {"cuda_device_name", cuda_device.name},
                               {"cuda_device_memory_mb",
                                cuda_device.memory_mb},
                               {"models_resident", models_resident},
                               {"failures", multimodal_progress.failures},
                               {"quality_gate", multimodal_progress.quality_gate},
                               {"quality_dataset_version",
                                multimodal_progress.quality_dataset_version},
                               {"recall_at_5", multimodal_progress.recall_at_5},
                               {"mean_reciprocal_rank",
                                multimodal_progress.mean_reciprocal_rank},
                               {"false_trigger_rate",
                                multimodal_progress.false_trigger_rate},
                               {"listener_state",
                                suggestion_activity_monitor.active()
                                    ? "active"
                                    : "sleeping"},
                               {"active_client", active_client_name},
                               {"diagnostics",
                                {{"foreground_wakes",
                                  diagnostics.foreground_wakes},
                                 {"editor_accepts",
                                  diagnostics.editor_accepts},
                                 {"recovery_successes",
                                  diagnostics.recovery_successes},
                                 {"control_rejections",
                                  diagnostics.control_rejections},
                                 {"text_events", diagnostics.text_events},
                                 {"watchdog_recoveries",
                                  diagnostics.watchdog_recoveries},
                                 {"triggers", diagnostics.triggers},
                                 {"empty_candidates",
                                  diagnostics.empty_candidates},
                                 {"stale_revisions",
                                  diagnostics.stale_revisions},
                                 {"no_targets", diagnostics.no_targets},
                                 {"no_text_events",
                                  diagnostics.no_text_events},
                                 {"no_triggers", diagnostics.no_triggers},
                                 {"recall_empty", diagnostics.recall_empty},
                                 {"filtered_empty",
                                  diagnostics.filtered_empty},
                                 {"show_failed", diagnostics.show_failed},
                                 {"shown", diagnostics.shown},
                                 {"insert_failed",
                                  diagnostics.insert_failed}}},
                               {"multimodal_contract",
                                multimodal_contract.empty()
                                    ? "model_contract_unavailable"
                                    : multimodal_contract},
                               {"multimodal_active_version", multimodal_version},
                               {"dictionary_version",
                                default_dictionary.version},
                               {"dictionary_counts",
                                {{"manual", manual_count},
                                 {"dynamic", dynamic_count},
                                 {"default",
                                  default_dictionary.entries.size()},
                                 {"semantic", semantic_count}}}};
    };
    callbacks.cancel_suggestion_model_download = [] {
        bool asset_download_active = false;
        {
            std::scoped_lock lock(model_asset_mutex);
            if (model_asset_provisioner) {
                const auto asset_status = model_asset_provisioner->progress().status;
                asset_download_active =
                    asset_status == ohmymeme::ModelAssetProvisionStatus::downloading ||
                    asset_status == ohmymeme::ModelAssetProvisionStatus::validating;
            }
        }
        if (!embedding_model_manager ||
            (!embedding_prepare_running && !asset_download_active)) {
            return nlohmann::json{{"ok", false},
                                  {"error", "model_not_ready"}};
        }
        embedding_build_cancel_requested = true;
        embedding_resource_wait_changed.notify_all();
        embedding_model_manager->cancel();
        {
            std::scoped_lock lock(model_asset_mutex);
            if (model_asset_provisioner) {
                model_asset_provisioner->cancel();
            }
        }
        return nlohmann::json{{"ok", true}};
    };
    callbacks.stop_suggestion_index_build = [] {
        embedding_build_cancel_requested = true;
        embedding_resource_wait_changed.notify_all();
        if (embedding_model_manager) {
            embedding_model_manager->cancel();
        }
        {
            std::scoped_lock lock(model_asset_mutex);
            if (model_asset_provisioner) {
                model_asset_provisioner->cancel();
            }
        }
        std::scoped_lock lock(embedding_mutex);
        if (embedding_index) {
            embedding_index->cancel_pending();
        }
        if (database) {
            database->set_suggestion_index_meta("state", "cancelled");
        }
        update_embedding_settings(
            database ? database->suggestion_index_meta("model_id")
                     : std::string(),
            "cancelled");
        {
            std::scoped_lock progress_lock(multimodal_progress_mutex);
            multimodal_build_progress.stage =
                ohmymeme::IndexBuildStage::cancelled;
            multimodal_build_progress.current_file.clear();
        }
        return nlohmann::json{{"ok", true}};
    };
    callbacks.recheck_suggestion_build_resources = [] {
        if (!embedding_prepare_running) {
            return nlohmann::json{{"ok", false},
                                  {"error", "model_not_ready"}};
        }
        {
            std::scoped_lock lock(embedding_resource_wait_mutex);
            ++embedding_resource_recheck_generation;
        }
        embedding_resource_wait_changed.notify_all();
        return nlohmann::json{{"ok", true}};
    };
    callbacks.release_suggestion_model_memory = [] {
        embedding_build_cancel_requested = true;
        const auto result = runtime_release_controller.request_release([] {
            release_active_multimodal_sessions();
            std::scoped_lock lock(embedding_mutex);
            if (embedding_index) {
                embedding_index->release_model_memory();
            }
            if (runtime_text_index) {
                runtime_text_index->release_model_memory();
            }
        });
        return nlohmann::json{
            {"ok", true},
            {"status",
             result == ohmymeme::SuggestionRuntimeReleaseResult::release_pending
                 ? "release_pending"
                 : "released"}};
    };
    callbacks.delete_suggestion_model = [] {
        if (!embedding_model_manager || embedding_prepare_running) {
            return nlohmann::json{{"ok", false},
                                  {"error", "model_busy"}};
        }
        {
            std::scoped_lock lock(embedding_mutex);
            if (embedding_index) {
                embedding_index->stop();
                embedding_index->clear();
                embedding_index.reset();
            }
            if (runtime_text_index) {
                runtime_text_index->release_model_memory();
                runtime_text_index.reset();
            }
        }
        multimodal_index_store.reset();
        embedding_model_manager->remove_assets();
        multimodal_assets_ready = false;
        {
            std::scoped_lock lock(model_asset_mutex);
            if (model_asset_provisioner) {
                model_asset_provisioner->remove_assets();
                model_asset_provisioner.reset();
            } else {
                const auto registry = ohmymeme::load_model_asset_registry(
                    data_path() / L"suggestion-model" /
                    L"model-assets.json");
                if (registry.status ==
                    ohmymeme::ModelAssetRegistryStatus::ready) {
                    ohmymeme::ModelAssetProvisioner provisioner(
                        data_path() / L"suggestion-model", registry.registry);
                    provisioner.remove_assets();
                }
            }
        }
        remove_embedding_index_files(active_embedding_index_path());
        remove_embedding_index_files(data_path() / L"suggestion-index.db");
        remove_embedding_index_files(data_path() / L"suggestion-multimodal.db");
        remove_embedding_index_files(data_path() /
                                     L"suggestion-runtime-text.db");
        std::error_code runtime_text_error;
        std::filesystem::remove_all(data_path() / L"suggestion-model" /
                                        L"runtime-text",
                                    runtime_text_error);
        if (database) {
            database->set_suggestion_index_meta("embedding_index_file", "");
        }
        multimodal_index_store =
            std::make_unique<ohmymeme::MultimodalIndexStore>(
                data_path() / L"suggestion-multimodal.db");
        {
            std::scoped_lock progress_lock(multimodal_progress_mutex);
            multimodal_build_progress = {};
            multimodal_active_version.clear();
            multimodal_model_contract.clear();
        }
        update_embedding_settings("", "not_ready");
        return nlohmann::json{{"ok", true}};
    };
    callbacks.rebuild_suggestion_index = [] {
        embedding_index_dirty = true;
        start_embedding_preparation(true);
        return nlohmann::json{{"ok", true}};
    };
    callbacks.suggestion_settings_changed = [](bool enabled,
                                               bool newly_enabled) {
        if (suggestion_controller) {
            suggestion_controller->set_trigger_strategy(
                suggestion_trigger_strategy());
        }
        if (!enabled) {
            embedding_build_cancel_requested = true;
            if (embedding_model_manager) {
                embedding_model_manager->cancel();
            }
            release_active_multimodal_sessions();
            std::scoped_lock lock(embedding_mutex);
            if (embedding_index) {
                embedding_index->release_model_memory();
            }
            if (runtime_text_index) {
                runtime_text_index->release_model_memory();
            }
            return;
        }
        const auto state = settings_store
                               ? settings_store->get().value(
                                     "suggestion_index_state", std::string())
                               : std::string();
        start_embedding_preparation(newly_enabled &&
                                    (state == "error" || state == "cancelled" ||
                                     state == "not_ready"));
    };
    ohmymeme::bind_settings_api(context.bridge, *settings_store, callbacks,
                                ohmymeme::SettingsApiSurface::Settings);
    ohmymeme::InputApiCallbacks input_callbacks;
    input_callbacks.select_files = [&context] {
        return ohmymeme::select_image_files(
            reinterpret_cast<std::uintptr_t>(context.window));
    };
    input_callbacks.memes_changed = [] { mark_embedding_index_dirty(); };
    ohmymeme::bind_input_api(context.bridge, *database, data_api_paths.cache,
                             data_api_paths.manifest, input_callbacks, false,
                             current_import_options());
    ohmymeme::NetworkApiCallbacks network_callbacks;
    network_callbacks.choose_log_output = [&context] {
        return select_log_output(context.window);
    };
    network_callbacks.diagnostic_state = [] { return sync_service->progress(); };
    network_callbacks.memes_changed = [] { mark_embedding_index_dirty(); };
    ohmymeme::bind_network_api(context.bridge, *database, *settings_store,
                               data_api_paths.cache, data_api_paths.manifest,
                               network_callbacks, false);
    ohmymeme::SyncApiCallbacks sync_callbacks;
    sync_callbacks.refresh_main = [] {
        mark_embedding_index_dirty();
        if (main_context && main_context->window != nullptr) {
            PostMessageW(main_context->window, kRefreshDataMessage, 0, 0);
        }
    };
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
            mark_embedding_index_dirty();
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
                                        auto* dispatcher =
                                            low_latency_bridge_method(message)
                                                ? stable_context->read_bridge.get()
                                                : stable_context->async_bridge.get();
                                        dispatcher->dispatch(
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

    if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
        (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
        message == WM_SETFOCUS) {
        ohmymeme::note_suggestion_ui_input();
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
            if (message == kShowExistingInstanceMessage && context != nullptr &&
                context->is_main) {
                show_main_window();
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
                notify_webui_visibility(*context, false);
                ShowWindow(window, SW_HIDE);
                ohmymeme::set_suggestion_ui_visible(
                    (main_context && main_context->window &&
                     IsWindowVisible(main_context->window)) ||
                    (settings_context && settings_context->window &&
                     IsWindowVisible(settings_context->window)));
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
            } else if (wparam == kSuggestionProbeTimer) {
                KillTimer(window, kSuggestionProbeTimer);
                process_suggestion_activity();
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
        case kSuggestionResultsMessage: {
            std::unique_ptr<SuggestionQueryResult> result(
                reinterpret_cast<SuggestionQueryResult*>(lparam));
            if (result && suggestion_controller) {
                suggestion_controller->apply_results(
                    result->snapshot, std::move(result->recommendations));
            }
            return 0;
        }
        case kSuggestionActivityMessage: {
            const auto now =
                ohmymeme::SuggestionActivityMonitor::Clock::now();
            if (wparam == EVENT_SYSTEM_FOREGROUND) {
                suggestion_text_subscription.clear();
                const auto foreground = reinterpret_cast<HWND>(lparam);
                const auto kind = ohmymeme::classify_input_window(
                    reinterpret_cast<std::uintptr_t>(foreground));
                suggestion_activity_monitor.on_foreground(
                    kind, reinterpret_cast<std::uintptr_t>(foreground), now);
                if (kind != ohmymeme::InputClientKind::unknown) {
                    suggestion_diagnostics.record(
                        ohmymeme::SuggestionDiagnosticEvent::foreground_wake);
                }
                ohmymeme::write_diagnostic_log(
                    "suggestion_activity",
                    "foreground client=" +
                        std::to_string(static_cast<int>(kind)));
            } else if (wparam == EVENT_OBJECT_FOCUS) {
                suggestion_text_subscription.clear();
                const auto foreground = GetForegroundWindow();
                const auto kind = ohmymeme::classify_input_window(
                    reinterpret_cast<std::uintptr_t>(foreground));
                if (kind == ohmymeme::InputClientKind::unknown) {
                    suggestion_activity_monitor.on_foreground(kind, 0, now);
                } else if (!suggestion_activity_monitor.active() ||
                           suggestion_activity_monitor.client() != kind) {
                    suggestion_activity_monitor.on_foreground(
                        kind, reinterpret_cast<std::uintptr_t>(foreground),
                        now);
                } else {
                    suggestion_activity_monitor.on_focus_event(now);
                }
            } else if (wparam == kSuggestionTextChangedActivity) {
                suggestion_diagnostics.record(
                    ohmymeme::SuggestionDiagnosticEvent::text_event);
                suggestion_activity_monitor.on_text_event(now);
            }
            process_suggestion_activity();
            return 0;
        }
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
                    stop_suggestion_activity_monitor();
                    stop_suggestion_query_worker();
                    if (suggestion_controller) {
                        suggestion_controller->stop();
                    }
                    suggestion_controller.reset();
                    suggestion_window.reset();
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
    context->read_bridge =
        std::make_unique<ohmymeme::AsyncBridgeDispatcher>(
            context->bridge,
            std::set<std::string>{"get_settings", "get_init_data",
                                  "search_memes", "get_tags",
                                  "get_collections",
                                  "get_suggestion_model_progress"},
            2, 64);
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
    ohmymeme::set_suggestion_ui_visible(true);
    UpdateWindow(settings_context->window);
    if (settings_context->webview) {
        settings_context->webview->ExecuteScript(
            L"if (typeof getSettings === 'function') { getSettings(); } "
            L"if (typeof refreshHiddenCollections === 'function') { "
            L"refreshHiddenCollections(); } "
            L"if (typeof onNativeWindowVisibilityChanged === 'function') { "
            L"onNativeWindowVisibilityChanged(true); }",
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
    if (const auto worker_result = run_qwen_worker(); worker_result >= 0) {
        return worker_result;
    }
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
        notify_existing_instance();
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
    multimodal_index_store =
        std::make_unique<ohmymeme::MultimodalIndexStore>(
            runtime_data / L"suggestion-multimodal.db");
    multimodal_active_version = multimodal_index_store->active_version();
    refresh_dynamic_suggestion_vocabulary();
    const auto embedding_contract =
        ohmymeme::default_embedding_model_contract();
    embedding_model_manager =
        std::make_unique<ohmymeme::EmbeddingModelManager>(
            runtime_data / L"suggestion-model", embedding_contract);
    // Publish only the small pinned contract at startup; model bytes stay lazy.
    publish_packaged_model_asset_registry();
    recommendation_service = std::make_unique<ohmymeme::RecommendationService>(
        *database, [](const std::string& text, std::size_t limit) {
            std::scoped_lock lock(embedding_mutex);
            if (!runtime_text_index) {
                return std::vector<ohmymeme::SemanticRecommendation>{};
            }
            std::vector<ohmymeme::SemanticRecommendation> result;
            for (const auto& match : runtime_text_index->search(
                     widen(text), (std::max<std::size_t>)(limit * 4, 72),
                     0.42F)) {
                result.push_back({match.meme_id, match.score});
            }
            return result;
        });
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
        mark_embedding_index_dirty();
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

    suggestion_window = std::make_unique<ohmymeme::SuggestionWindow>(
        instance, [](const ohmymeme::SuggestionClick& click) {
            if (suggestion_controller) {
                suggestion_controller->click(click);
            }
        });
    ohmymeme::SuggestionControllerCallbacks suggestion_callbacks;
    suggestion_callbacks.inspect = [] {
        auto target = ohmymeme::inspect_foreground_input();
        if (!ohmymeme::input_target_ready(target) || !settings_store) {
            return target;
        }
        const auto settings = settings_store->get();
        const bool native_disabled =
            target.kind == ohmymeme::InputClientKind::qq
                ? settings.value("qq_native_suggestion_disabled", false)
                : settings.value("wechat_native_suggestion_disabled", false);
        if (!native_disabled) {
            target.supported = false;
            target.reason = "native_suggestion_not_disabled";
        }
        return target;
    };
    suggestion_callbacks.query_async = [](const auto& snapshot) {
        enqueue_suggestion_query(snapshot);
    };
    suggestion_callbacks.show = [](const auto& recommendations,
                                   const auto& snapshot) {
        if (!suggestion_window || !database) {
            return false;
        }
        std::vector<ohmymeme::SuggestionWindowItem> items;
        for (const auto& recommendation : recommendations) {
            const auto row = database->get_by_id(recommendation.meme_id);
            if (row.is_null()) {
                continue;
            }
            const auto path = data_api_paths.cache /
                              row.at("filename").get<std::string>();
            if (std::filesystem::is_regular_file(path)) {
                items.push_back({recommendation.meme_id, path});
            }
        }
        if (items.empty()) {
            suggestion_diagnostics.record(
                ohmymeme::SuggestionDiagnosticEvent::filtered_empty);
            return false;
        }
        return suggestion_window->show(items, snapshot.edit_rect,
                                       snapshot.target_key);
    };
    suggestion_callbacks.hide = [] {
        if (suggestion_window) {
            suggestion_window->hide();
        }
    };
    suggestion_callbacks.insert = [](long long meme_id,
                                     const ohmymeme::InputTarget& target) {
        if (!database || !settings_store || !main_context) {
            return ohmymeme::SuggestionInsertResult{false,
                                                     "insert_unavailable"};
        }
        return ohmymeme::insert_suggestion_meme(
            *database, *settings_store, data_api_paths.cache, meme_id, target,
            reinterpret_cast<std::uintptr_t>(main_context->window));
    };
    suggestion_callbacks.record_use = [](long long meme_id) {
        if (database) {
            database->record_use(meme_id);
        }
    };
    suggestion_callbacks.vocabulary_snapshot_provider = [] {
        std::scoped_lock lock(suggestion_vocabulary_mutex);
        return suggestion_vocabulary_snapshot;
    };
    suggestion_callbacks.record_success =
        [](long long meme_id, const ohmymeme::TextSnapshot& snapshot,
           const ohmymeme::InputTarget& target) {
            if (!database) {
                return;
            }
            const auto row = database->get_by_id(meme_id);
            if (row.is_null()) {
                return;
            }
            const auto phrase = narrow(snapshot.text);
            database->record_suggestion_success(
                phrase, phrase, {}, meme_id,
                row.value("file_hash", std::string()),
                settings_store
                    ? settings_store->get().value("suggestion_model_id",
                                                   std::string())
                    : std::string(),
                target.kind == ohmymeme::InputClientKind::qq ? "qq"
                                                             : "wechat");
            refresh_dynamic_suggestion_vocabulary();
        };
    suggestion_callbacks.diagnostic_event = [](auto event) {
        suggestion_diagnostics.record(event);
    };
    suggestion_controller = std::make_unique<ohmymeme::SuggestionController>(
        std::move(suggestion_callbacks));
    suggestion_controller->set_trigger_strategy(suggestion_trigger_strategy());
    start_suggestion_query_worker();
    if (settings_store->get().value("smart_suggestion_enabled", false)) {
        load_active_embedding_index();
        start_embedding_preparation();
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
        start_suggestion_activity_monitor();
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
    if (settings_context && settings_context->read_bridge) {
        settings_context->read_bridge->stop();
    }
    if (main_context && main_context->async_bridge) {
        main_context->async_bridge->stop();
    }
    if (main_context && main_context->read_bridge) {
        main_context->read_bridge->stop();
    }
    remove_shell_integrations();
    {
        std::scoped_lock lock(wechat_daily_mutex);
        if (wechat_daily_thread.joinable()) {
            wechat_daily_thread.join();
        }
    }
    settings_context.reset();
    stop_suggestion_query_worker();
    suggestion_controller.reset();
    suggestion_window.reset();
    main_context.reset();
    if (embedding_model_manager) {
        embedding_model_manager->cancel();
    }
    embedding_build_cancel_requested = true;
    static_cast<void>(runtime_release_controller.request_release([] {
        release_active_multimodal_sessions();
    }));
    {
        std::scoped_lock lock(model_asset_mutex);
        if (model_asset_provisioner) {
            model_asset_provisioner->cancel();
        }
    }
    if (embedding_prepare_thread.joinable()) {
        embedding_prepare_thread.join();
    }
    {
        std::scoped_lock lock(model_asset_mutex);
        model_asset_provisioner.reset();
    }
    {
        std::scoped_lock lock(embedding_mutex);
        if (embedding_index) {
            embedding_index->release_model_memory();
            embedding_index.reset();
        }
        if (runtime_text_index) {
            runtime_text_index->release_model_memory();
            runtime_text_index.reset();
        }
    }
    embedding_model_manager.reset();
    multimodal_index_store.reset();
    adb_import_service.reset();
    qqnt_service.reset();
    sync_service.reset();
    recommendation_service.reset();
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
