#include "ohmymeme/suggestion_build_scheduler.h"

#include <dxgi1_4.h>
#include <psapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <thread>

namespace ohmymeme {
namespace {

std::atomic_bool ui_visible = false;
std::atomic<ULONGLONG> last_ui_input = 0;

constexpr std::uint64_t mib = 1024ULL * 1024ULL;
constexpr std::uint64_t gib = 1024ULL * mib;

std::uint64_t saturating_add(std::uint64_t left, std::uint64_t right) {
    const auto maximum = (std::numeric_limits<std::uint64_t>::max)();
    return left > maximum - right ? maximum : left + right;
}

std::uint64_t saturating_multiply(std::uint64_t left, std::uint64_t right) {
    const auto maximum = (std::numeric_limits<std::uint64_t>::max)();
    if (left == 0 || right == 0) return 0;
    return left > maximum / right ? maximum : left * right;
}

std::uint64_t scale_model_commit(std::uint64_t bytes) {
    const auto whole = saturating_multiply(bytes / 100ULL, 135ULL);
    const auto remainder = bytes % 100ULL;
    const auto fraction = (remainder * 135ULL + 99ULL) / 100ULL;
    return saturating_add(whole, fraction);
}

bool improved_by(std::uint64_t current, std::uint64_t baseline,
                 std::uint64_t threshold) {
    return current >= baseline && current - baseline >= threshold;
}

std::optional<SuggestionGpuAdapterLuid> cuda_device_zero_luid() {
    const auto module = LoadLibraryW(L"nvcuda.dll");
    if (!module) return std::nullopt;
    using CuInit = int(__stdcall*)(unsigned int);
    using CuDeviceGet = int(__stdcall*)(int*, int);
    using CuDeviceGetLuid = int(__stdcall*)(char*, unsigned int*, int);
    const auto initialize =
        reinterpret_cast<CuInit>(GetProcAddress(module, "cuInit"));
    const auto device_get =
        reinterpret_cast<CuDeviceGet>(GetProcAddress(module, "cuDeviceGet"));
    const auto device_luid = reinterpret_cast<CuDeviceGetLuid>(
        GetProcAddress(module, "cuDeviceGetLuid"));
    std::optional<SuggestionGpuAdapterLuid> result;
    int device = 0;
    char bytes[sizeof(LUID)]{};
    unsigned int node_mask = 0;
    if (initialize && device_get && device_luid && initialize(0) == 0 &&
        device_get(&device, 0) == 0 &&
        device_luid(bytes, &node_mask, device) == 0) {
        LUID luid{};
        std::memcpy(&luid, bytes, sizeof(luid));
        result = SuggestionGpuAdapterLuid{luid.LowPart, luid.HighPart};
    }
    FreeLibrary(module);
    return result;
}

void sample_gpu_memory(SuggestionResourceSnapshot& snapshot) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;

    std::vector<SuggestionGpuAdapterMemory> adapters;
    for (UINT index = 0;; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        const auto result = factory->EnumAdapters1(index, &adapter);
        if (result == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(result)) return;

        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) ||
            (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }

        Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
        if (FAILED(adapter.As(&adapter3))) continue;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(adapter3->QueryVideoMemoryInfo(
                0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            continue;
        }
        adapters.emplace_back(
            SuggestionGpuAdapterLuid{description.AdapterLuid.LowPart,
                                     description.AdapterLuid.HighPart},
            static_cast<std::uint64_t>(info.Budget),
            static_cast<std::uint64_t>(info.CurrentUsage));
    }
    const auto selected = select_suggestion_gpu_adapter_memory(
        adapters, cuda_device_zero_luid());
    if (selected) {
        snapshot.gpu_available = true;
        snapshot.gpu_budget_bytes = selected->budget_bytes;
        snapshot.gpu_usage_bytes = selected->usage_bytes;
        snapshot.gpu_available_bytes = selected->available_bytes;
    }
}

std::uint64_t file_time_value(const FILETIME& value) {
    ULARGE_INTEGER combined{};
    combined.LowPart = value.dwLowDateTime;
    combined.HighPart = value.dwHighDateTime;
    return combined.QuadPart;
}

bool foreground_is_fullscreen() {
    const auto window = GetForegroundWindow();
    if (!window || IsIconic(window)) {
        return false;
    }
    RECT bounds{};
    if (GetWindowRect(window, &bounds) == FALSE) {
        return false;
    }
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    if (!monitor || GetMonitorInfoW(monitor, &monitor_info) == FALSE) {
        return false;
    }
    const auto& work = monitor_info.rcMonitor;
    return bounds.left <= work.left && bounds.top <= work.top &&
           bounds.right >= work.right && bounds.bottom >= work.bottom;
}

bool system_is_busy() {
    static std::uint64_t previous_idle = 0;
    static std::uint64_t previous_kernel = 0;
    static std::uint64_t previous_user = 0;
    FILETIME idle{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetSystemTimes(&idle, &kernel, &user) == FALSE) {
        return false;
    }
    const auto idle_now = file_time_value(idle);
    const auto kernel_now = file_time_value(kernel);
    const auto user_now = file_time_value(user);
    const auto total_now = kernel_now + user_now;
    const auto previous_total = previous_kernel + previous_user;
    const auto total_delta = total_now - previous_total;
    const auto idle_delta = idle_now - previous_idle;
    previous_idle = idle_now;
    previous_kernel = kernel_now;
    previous_user = user_now;
    if (previous_total == 0 || total_delta == 0) {
        return false;
    }
    const auto busy_percent =
        100.0 * static_cast<double>(total_delta - (std::min)(idle_delta, total_delta)) /
        static_cast<double>(total_delta);
    return busy_percent >= 85.0;
}

}  // namespace

std::optional<SuggestionGpuAdapterMemory>
select_suggestion_gpu_adapter_memory(
    const std::vector<SuggestionGpuAdapterMemory>& adapters,
    const std::optional<SuggestionGpuAdapterLuid>& cuda_luid) {
    if (cuda_luid) {
        const auto found = std::find_if(
            adapters.begin(), adapters.end(), [&](const auto& adapter) {
                return adapter.luid == *cuda_luid;
            });
        if (found != adapters.end()) return *found;
    }
    if (adapters.empty()) return std::nullopt;
    return *std::max_element(
        adapters.begin(), adapters.end(), [](const auto& left,
                                             const auto& right) {
            return left.available_bytes < right.available_bytes;
        });
}

SuggestionResourceRequirements suggestion_build_resource_requirements(
    std::uint64_t declared_model_bytes, bool cuda_phase) {
    const auto scaled = scale_model_commit(declared_model_bytes);
    const auto commit =
        (std::max)(4ULL * gib, saturating_add(scaled, 2ULL * gib));
    const auto gpu = cuda_phase
                         ? saturating_add(declared_model_bytes, 2ULL * gib)
                         : 0;
    return {commit, gpu};
}

SuggestionResourceDecision suggestion_build_resource_decision(
    const SuggestionResourceSnapshot& snapshot,
    const SuggestionResourceRequirements& requirements) {
    if (snapshot.commit_available_bytes < requirements.commit_required_bytes) {
        return SuggestionResourceDecision::waiting_for_commit;
    }
    if (requirements.gpu_required_bytes != 0 &&
        (!snapshot.gpu_available ||
         snapshot.gpu_available_bytes < requirements.gpu_required_bytes)) {
        return SuggestionResourceDecision::waiting_for_gpu;
    }
    return SuggestionResourceDecision::ready;
}

std::uint64_t suggestion_cuda_gpu_mem_limit(
    const SuggestionResourceSnapshot& snapshot) {
    if (!snapshot.gpu_available || snapshot.gpu_available_bytes <= gib) {
        return 0;
    }
    return snapshot.gpu_available_bytes - gib;
}

bool suggestion_qwen_worker_gpu_exhausted(
    const SuggestionResourceSnapshot& snapshot) {
    constexpr std::uint64_t emergency_reserve = 128ULL * mib;
    return snapshot.gpu_available &&
           snapshot.gpu_available_bytes < emergency_reserve;
}

SuggestionResourceSnapshot sample_suggestion_resource_snapshot() {
    SuggestionResourceSnapshot snapshot;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory) != FALSE) {
        snapshot.physical_available_bytes = memory.ullAvailPhys;
    }

    PERFORMANCE_INFORMATION performance{};
    performance.cb = sizeof(performance);
    if (GetPerformanceInfo(&performance, sizeof(performance)) != FALSE) {
        const auto available_pages =
            performance.CommitLimit > performance.CommitTotal
                ? performance.CommitLimit - performance.CommitTotal
                : 0;
        snapshot.commit_available_bytes = saturating_multiply(
            static_cast<std::uint64_t>(available_pages),
            static_cast<std::uint64_t>(performance.PageSize));
    }
    sample_gpu_memory(snapshot);
    return snapshot;
}

SuggestionResourceRetryGate record_suggestion_resource_exhausted(
    const SuggestionResourceRetryGate& gate,
    const SuggestionResourceSnapshot& snapshot) {
    SuggestionResourceRetryGate updated = gate;
    const bool materially_improved =
        gate.has_snapshot &&
        (improved_by(snapshot.commit_available_bytes,
                     gate.snapshot.commit_available_bytes, 512ULL * mib) ||
         (snapshot.gpu_available && gate.snapshot.gpu_available &&
          improved_by(snapshot.gpu_available_bytes,
                      gate.snapshot.gpu_available_bytes, 512ULL * mib)));
    if (!gate.has_snapshot || materially_improved) {
        updated.snapshot = snapshot;
        updated.consecutive_resource_exhausted = 1;
        updated.has_snapshot = true;
        updated.blocked = false;
        return updated;
    }
    if (updated.consecutive_resource_exhausted < 3) {
        ++updated.consecutive_resource_exhausted;
    }
    updated.blocked = updated.consecutive_resource_exhausted >= 3;
    return updated;
}

bool suggestion_resource_retry_allowed(
    const SuggestionResourceRetryGate& gate,
    const SuggestionResourceSnapshot& snapshot) {
    if (!gate.blocked || !gate.has_snapshot) return true;
    constexpr std::uint64_t improvement = 512ULL * mib;
    const auto commit_improved = improved_by(snapshot.commit_available_bytes,
                                             gate.snapshot.commit_available_bytes,
                                             improvement);
    const auto gpu_improved =
        snapshot.gpu_available &&
        improved_by(snapshot.gpu_available_bytes,
                    gate.snapshot.gpu_available_bytes, improvement);
    return commit_improved || gpu_improved;
}

SuggestionBuildPolicy suggestion_build_policy(
    const SuggestionBuildEnvironment& environment, bool manual_full_rebuild) {
    if (environment.on_battery) {
        return {SuggestionBuildLoad::paused, std::chrono::milliseconds(0),
                std::chrono::seconds(5)};
    }
    if (manual_full_rebuild &&
        (environment.fullscreen_foreground || environment.high_system_load)) {
        return {SuggestionBuildLoad::balanced, std::chrono::milliseconds(250),
                std::chrono::milliseconds(0)};
    }
    if (environment.fullscreen_foreground || environment.high_system_load) {
        return {SuggestionBuildLoad::paused, std::chrono::milliseconds(0),
                std::chrono::seconds(5)};
    }
    if (environment.ui_active) {
        return {SuggestionBuildLoad::balanced, std::chrono::milliseconds(1),
                std::chrono::milliseconds(0)};
    }
    if (manual_full_rebuild) {
        return {SuggestionBuildLoad::high_performance,
                std::chrono::milliseconds(0), std::chrono::milliseconds(0)};
    }
    return {SuggestionBuildLoad::balanced, std::chrono::milliseconds(35),
            std::chrono::milliseconds(0)};
}

void SuggestionRuntimeReleaseController::begin_build() {
    std::scoped_lock lock(mutex_);
    build_active_ = true;
    cancel_requested_ = false;
    release_pending_ = false;
}

SuggestionRuntimeReleaseResult SuggestionRuntimeReleaseController::request_release(
    const std::function<void()>& release) {
    {
        std::scoped_lock lock(mutex_);
        cancel_requested_ = true;
        if (build_active_) {
            release_pending_ = true;
            return SuggestionRuntimeReleaseResult::release_pending;
        }
    }
    if (release) {
        release();
    }
    return SuggestionRuntimeReleaseResult::released;
}

void SuggestionRuntimeReleaseController::finish_build(
    const std::function<void()>& release) {
    bool should_release = false;
    {
        std::scoped_lock lock(mutex_);
        should_release = build_active_;
        build_active_ = false;
        release_pending_ = false;
    }
    if (should_release && release) {
        release();
    }
}

void finish_suggestion_build(
    std::atomic_bool& running, std::atomic_bool& cleanup_running,
    SuggestionRuntimeReleaseController& controller,
    const std::function<void()>& release) {
    cleanup_running = true;
    running = false;
    controller.finish_build(release);
    cleanup_running = false;
}

bool SuggestionRuntimeReleaseController::cancel_requested() const {
    std::scoped_lock lock(mutex_);
    return cancel_requested_;
}

bool SuggestionRuntimeReleaseController::release_pending() const {
    std::scoped_lock lock(mutex_);
    return release_pending_;
}

SuggestionBuildEnvironment sample_suggestion_build_environment() {
    SYSTEM_POWER_STATUS power{};
    const auto has_power = GetSystemPowerStatus(&power) != FALSE;
    return {has_power && power.ACLineStatus == 0,
            foreground_is_fullscreen(), system_is_busy(),
            suggestion_ui_active()};
}

void set_suggestion_ui_visible(bool visible) { ui_visible = visible; }

void note_suggestion_ui_input() { last_ui_input = GetTickCount64(); }

bool suggestion_ui_active() {
    const auto last = last_ui_input.load();
    return ui_visible.load() && last != 0 && GetTickCount64() - last <= 2000;
}

int suggestion_cpu_intra_op_threads() {
    if (suggestion_ui_active()) return 2;
    const auto logical = (std::max)(1U, std::thread::hardware_concurrency());
    return static_cast<int>((std::clamp)(logical / 2U, 1U, 8U));
}

int suggestion_cpu_inter_op_threads() { return suggestion_ui_active() ? 1 : 2; }

const char* suggestion_build_load_name(SuggestionBuildLoad load) {
    switch (load) {
        case SuggestionBuildLoad::high_performance:
            return "high_performance";
        case SuggestionBuildLoad::paused:
            return "paused";
        case SuggestionBuildLoad::balanced:
        default:
            return "balanced";
    }
}

}  // namespace ohmymeme
