#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ohmymeme {

struct SuggestionResourceSnapshot {
    std::uint64_t physical_available_bytes = 0;
    std::uint64_t commit_available_bytes = 0;
    std::uint64_t gpu_available_bytes = 0;
    std::uint64_t gpu_budget_bytes = 0;
    std::uint64_t gpu_usage_bytes = 0;
    bool gpu_available = false;
};

struct SuggestionResourceRequirements {
    std::uint64_t commit_required_bytes = 0;
    std::uint64_t gpu_required_bytes = 0;
};

enum class SuggestionResourceDecision {
    ready,
    waiting_for_commit,
    waiting_for_gpu,
};

struct SuggestionResourceRetryGate {
    SuggestionResourceSnapshot snapshot;
    std::uint32_t consecutive_resource_exhausted = 0;
    bool has_snapshot = false;
    bool blocked = false;
};

struct SuggestionGpuAdapterLuid {
    std::uint32_t low_part = 0;
    std::int32_t high_part = 0;

    bool operator==(const SuggestionGpuAdapterLuid&) const = default;
};

struct SuggestionGpuAdapterMemory {
    SuggestionGpuAdapterLuid luid;
    std::uint64_t budget_bytes = 0;
    std::uint64_t usage_bytes = 0;
    std::uint64_t available_bytes = 0;

    SuggestionGpuAdapterMemory(SuggestionGpuAdapterLuid adapter_luid,
                               std::uint64_t budget,
                               std::uint64_t usage)
        : luid(adapter_luid),
          budget_bytes(budget),
          usage_bytes(usage),
          available_bytes(budget > usage ? budget - usage : 0) {}
};

// Selects the CUDA target adapter, or the largest-budget adapter when unknown.
[[nodiscard]] std::optional<SuggestionGpuAdapterMemory>
select_suggestion_gpu_adapter_memory(
    const std::vector<SuggestionGpuAdapterMemory>& adapters,
    const std::optional<SuggestionGpuAdapterLuid>& cuda_luid);

// Computes conservative phase requirements without overflowing byte counts.
[[nodiscard]] SuggestionResourceRequirements
suggestion_build_resource_requirements(std::uint64_t declared_model_bytes,
                                       bool cuda_phase);

// Evaluates a sampled resource snapshot for a CPU-only or CUDA phase.
[[nodiscard]] SuggestionResourceDecision suggestion_build_resource_decision(
    const SuggestionResourceSnapshot& snapshot,
    const SuggestionResourceRequirements& requirements);

// Caps a CUDA phase below the current DXGI headroom, preserving one GiB.
[[nodiscard]] std::uint64_t suggestion_cuda_gpu_mem_limit(
    const SuggestionResourceSnapshot& snapshot);

// Stops a Qwen worker only when the adapter is genuinely near exhaustion.
[[nodiscard]] bool suggestion_qwen_worker_gpu_exhausted(
    const SuggestionResourceSnapshot& snapshot);

// Samples Windows physical, commit, and optional DXGI local-memory resources.
[[nodiscard]] SuggestionResourceSnapshot sample_suggestion_resource_snapshot();

// Records a resource-exhausted attempt for scheduler retry gating.
[[nodiscard]] SuggestionResourceRetryGate record_suggestion_resource_exhausted(
    const SuggestionResourceRetryGate& gate,
    const SuggestionResourceSnapshot& snapshot);

// Allows a blocked retry after commit or GPU availability improves by 512 MiB.
[[nodiscard]] bool suggestion_resource_retry_allowed(
    const SuggestionResourceRetryGate& gate,
    const SuggestionResourceSnapshot& snapshot);

struct SuggestionBuildEnvironment {
    bool on_battery = false;
    bool fullscreen_foreground = false;
    bool high_system_load = false;
    bool ui_active = false;
};

enum class SuggestionBuildLoad {
    high_performance,
    balanced,
    paused,
};

struct SuggestionBuildPolicy {
    SuggestionBuildLoad load = SuggestionBuildLoad::balanced;
    std::chrono::milliseconds inter_item_delay{0};
    std::chrono::milliseconds retry_delay{0};
};

enum class SuggestionRuntimeReleaseResult { released, release_pending };

// Keeps runtime destruction on the build-owner thread while work is active.
class SuggestionRuntimeReleaseController {
public:
    void begin_build();
    [[nodiscard]] SuggestionRuntimeReleaseResult request_release(
        const std::function<void()>& release);
    void finish_build(const std::function<void()>& release);
    [[nodiscard]] bool cancel_requested() const;
    [[nodiscard]] bool release_pending() const;

private:
    mutable std::mutex mutex_;
    bool build_active_ = false;
    bool cancel_requested_ = false;
    bool release_pending_ = false;
};

// Marks a build finished before potentially blocking runtime destruction.
void finish_suggestion_build(
    std::atomic_bool& running, std::atomic_bool& cleanup_running,
    SuggestionRuntimeReleaseController& controller,
    const std::function<void()>& release);

// Chooses a conservative local indexing policy for current machine activity.
[[nodiscard]] SuggestionBuildPolicy suggestion_build_policy(
    const SuggestionBuildEnvironment& environment, bool manual_full_rebuild);

// Samples battery, fullscreen foreground application, and system load on Windows.
[[nodiscard]] SuggestionBuildEnvironment sample_suggestion_build_environment();

[[nodiscard]] const char* suggestion_build_load_name(SuggestionBuildLoad load);

// Tracks visible app windows and recent input for UI-priority inference.
void set_suggestion_ui_visible(bool visible);
void note_suggestion_ui_input();
[[nodiscard]] bool suggestion_ui_active();
[[nodiscard]] int suggestion_cpu_intra_op_threads();
[[nodiscard]] int suggestion_cpu_inter_op_threads();

}  // namespace ohmymeme
