#include "ohmymeme/suggestion_build_scheduler.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <thread>

int main() {
    constexpr std::uint64_t mib = 1024ULL * 1024ULL;
    constexpr std::uint64_t gib = 1024ULL * mib;

    const auto cpu_requirements =
        ohmymeme::suggestion_build_resource_requirements(8ULL * gib, false);
    const auto expected_commit =
        ((8ULL * gib * 135ULL) + 99ULL) / 100ULL + 2ULL * gib;
    if (cpu_requirements.commit_required_bytes != expected_commit ||
        cpu_requirements.gpu_required_bytes != 0) {
        std::cerr << "CPU phase resource requirements are incorrect\n";
        return 9;
    }

    const auto cuda_requirements =
        ohmymeme::suggestion_build_resource_requirements(8ULL * gib, true);
    if (cuda_requirements.commit_required_bytes != expected_commit ||
        cuda_requirements.gpu_required_bytes != 10ULL * gib) {
        std::cerr << "CUDA phase resource requirements are incorrect\n";
        return 10;
    }

    const auto minimum_requirements =
        ohmymeme::suggestion_build_resource_requirements(1, false);
    if (minimum_requirements.commit_required_bytes != 4ULL * gib) {
        std::cerr << "minimum commit requirement is not four GiB\n";
        return 11;
    }

    const auto saturated_requirements =
        ohmymeme::suggestion_build_resource_requirements(
            (std::numeric_limits<std::uint64_t>::max)(), true);
    if (saturated_requirements.commit_required_bytes !=
            (std::numeric_limits<std::uint64_t>::max)() ||
        saturated_requirements.gpu_required_bytes !=
            (std::numeric_limits<std::uint64_t>::max)()) {
        std::cerr << "resource requirement arithmetic overflowed\n";
        return 12;
    }

    const ohmymeme::SuggestionResourceSnapshot cpu_snapshot{
        12ULL * gib, expected_commit, 0, 0, 0, false};
    if (ohmymeme::suggestion_build_resource_decision(cpu_snapshot,
                                                     cpu_requirements) !=
        ohmymeme::SuggestionResourceDecision::ready) {
        std::cerr << "CPU phase incorrectly required GPU telemetry\n";
        return 13;
    }

    auto constrained_snapshot = cpu_snapshot;
    constrained_snapshot.commit_available_bytes = expected_commit - 1;
    if (ohmymeme::suggestion_build_resource_decision(constrained_snapshot,
                                                     cuda_requirements) !=
        ohmymeme::SuggestionResourceDecision::waiting_for_commit) {
        std::cerr << "low commit was not prioritized\n";
        return 14;
    }
    constrained_snapshot.commit_available_bytes = expected_commit;
    if (ohmymeme::suggestion_build_resource_decision(constrained_snapshot,
                                                     cuda_requirements) !=
        ohmymeme::SuggestionResourceDecision::waiting_for_gpu) {
        std::cerr << "missing GPU telemetry did not block CUDA phase\n";
        return 15;
    }
    constrained_snapshot.gpu_available = true;
    constrained_snapshot.gpu_budget_bytes = 12ULL * gib;
    constrained_snapshot.gpu_usage_bytes = 2ULL * gib;
    constrained_snapshot.gpu_available_bytes = 10ULL * gib;
    if (ohmymeme::suggestion_build_resource_decision(constrained_snapshot,
                                                     cuda_requirements) !=
        ohmymeme::SuggestionResourceDecision::ready) {
        std::cerr << "sufficient CUDA resources were not accepted\n";
        return 16;
    }
    if (ohmymeme::suggestion_cuda_gpu_mem_limit(constrained_snapshot) !=
        9ULL * gib) {
        std::cerr << "CUDA memory limit did not preserve one GiB\n";
        return 161;
    }
    constexpr std::uint64_t qwen_declared_bytes = 3724224737ULL;
    const auto qwen_requirements =
        ohmymeme::suggestion_build_resource_requirements(qwen_declared_bytes,
                                                         true);
    auto rtx3080_snapshot = constrained_snapshot;
    rtx3080_snapshot.commit_available_bytes = 16ULL * gib;
    rtx3080_snapshot.gpu_budget_bytes = 10ULL * gib;
    rtx3080_snapshot.gpu_usage_bytes = 2ULL * gib;
    rtx3080_snapshot.gpu_available_bytes = 8ULL * gib;
    if (ohmymeme::suggestion_build_resource_decision(rtx3080_snapshot,
                                                     qwen_requirements) !=
            ohmymeme::SuggestionResourceDecision::ready ||
        ohmymeme::suggestion_cuda_gpu_mem_limit(rtx3080_snapshot) !=
            7ULL * gib) {
        std::cerr << "Qwen was blocked on a usable 10 GiB adapter budget\n";
        return 164;
    }
    auto tight_gpu_snapshot = constrained_snapshot;
    tight_gpu_snapshot.gpu_available_bytes = gib;
    if (ohmymeme::suggestion_cuda_gpu_mem_limit(tight_gpu_snapshot) != 0) {
        std::cerr << "tight GPU budget produced an unsafe memory limit\n";
        return 162;
    }
    auto missing_gpu_snapshot = constrained_snapshot;
    missing_gpu_snapshot.gpu_available = false;
    if (ohmymeme::suggestion_cuda_gpu_mem_limit(missing_gpu_snapshot) != 0) {
        std::cerr << "missing DXGI telemetry produced a fabricated limit\n";
        return 163;
    }
    auto qwen_emergency_snapshot = rtx3080_snapshot;
    qwen_emergency_snapshot.gpu_available_bytes = 128ULL * mib;
    if (ohmymeme::suggestion_qwen_worker_gpu_exhausted(
            qwen_emergency_snapshot)) {
        std::cerr << "Qwen aborted at the supported emergency boundary\n";
        return 165;
    }
    --qwen_emergency_snapshot.gpu_available_bytes;
    if (!ohmymeme::suggestion_qwen_worker_gpu_exhausted(
            qwen_emergency_snapshot)) {
        std::cerr << "Qwen did not abort below the emergency boundary\n";
        return 166;
    }
    qwen_emergency_snapshot.gpu_available = false;
    if (ohmymeme::suggestion_qwen_worker_gpu_exhausted(
            qwen_emergency_snapshot)) {
        std::cerr << "missing GPU telemetry fabricated resource exhaustion\n";
        return 167;
    }

    ohmymeme::SuggestionResourceRetryGate retry_gate;
    const ohmymeme::SuggestionResourceSnapshot failed_snapshot{
        8ULL * gib, 6ULL * gib, 2ULL * gib, 10ULL * gib, 8ULL * gib, true};
    for (int attempt = 0; attempt < 3; ++attempt) {
        retry_gate = ohmymeme::record_suggestion_resource_exhausted(
            retry_gate, failed_snapshot);
    }
    if (!retry_gate.blocked ||
        ohmymeme::suggestion_resource_retry_allowed(retry_gate,
                                                    failed_snapshot)) {
        std::cerr << "third identical resource failure did not block retry\n";
        return 17;
    }
    auto small_improvement = failed_snapshot;
    small_improvement.commit_available_bytes += 512ULL * mib - 1;
    small_improvement.gpu_available_bytes += 512ULL * mib - 1;
    if (ohmymeme::suggestion_resource_retry_allowed(retry_gate,
                                                    small_improvement)) {
        std::cerr << "sub-threshold resource improvement unblocked retry\n";
        return 18;
    }
    auto commit_improvement = failed_snapshot;
    commit_improvement.commit_available_bytes += 512ULL * mib;
    if (!ohmymeme::suggestion_resource_retry_allowed(retry_gate,
                                                     commit_improvement)) {
        std::cerr << "commit improvement did not unblock retry\n";
        return 19;
    }
    auto gpu_improvement = failed_snapshot;
    gpu_improvement.gpu_available_bytes += 512ULL * mib;
    if (!ohmymeme::suggestion_resource_retry_allowed(retry_gate,
                                                     gpu_improvement)) {
        std::cerr << "GPU improvement did not unblock retry\n";
        return 20;
    }
    const auto changed_snapshot_gate =
        ohmymeme::record_suggestion_resource_exhausted(retry_gate,
                                                       commit_improvement);
    if (changed_snapshot_gate.blocked ||
        changed_snapshot_gate.consecutive_resource_exhausted != 1) {
        std::cerr << "a changed resource snapshot did not start a new streak\n";
        return 21;
    }

    auto early_gate = ohmymeme::record_suggestion_resource_exhausted(
        {}, failed_snapshot);
    early_gate = ohmymeme::record_suggestion_resource_exhausted(
        early_gate, commit_improvement);
    if (early_gate.blocked ||
        early_gate.consecutive_resource_exhausted != 1) {
        std::cerr << "early resource improvement did not reset retry streak\n";
        return 213;
    }

    ohmymeme::SuggestionResourceRetryGate jitter_gate;
    for (std::uint64_t attempt = 0; attempt < 3; ++attempt) {
        auto jittered = failed_snapshot;
        jittered.physical_available_bytes -= attempt * 4096ULL;
        jittered.commit_available_bytes += attempt * 4096ULL;
        jittered.gpu_available_bytes += attempt * 4096ULL;
        jittered.gpu_usage_bytes -= attempt * 4096ULL;
        jitter_gate = ohmymeme::record_suggestion_resource_exhausted(
            jitter_gate, jittered);
    }
    if (!jitter_gate.blocked ||
        jitter_gate.consecutive_resource_exhausted != 3) {
        std::cerr << "sub-threshold resource jitter reset the retry streak\n";
        return 211;
    }

    const std::vector<ohmymeme::SuggestionGpuAdapterMemory> adapters{
        {{1, 0}, 12ULL * gib, 1ULL * gib},
        {{2, 0}, 10ULL * gib, 8ULL * gib}};
    const auto selected = ohmymeme::select_suggestion_gpu_adapter_memory(
        adapters, ohmymeme::SuggestionGpuAdapterLuid{2, 0});
    if (!selected || selected->luid.low_part != 2 ||
        selected->available_bytes != 2ULL * gib) {
        std::cerr << "GPU resource selection ignored the CUDA device LUID\n";
        return 212;
    }

    const auto sampled = ohmymeme::sample_suggestion_resource_snapshot();
    if (sampled.physical_available_bytes == 0 ||
        sampled.commit_available_bytes == 0) {
        std::cerr << "Windows memory resource sampling failed\n";
        return 22;
    }
    const auto expected_gpu_available =
        sampled.gpu_budget_bytes > sampled.gpu_usage_bytes
            ? sampled.gpu_budget_bytes - sampled.gpu_usage_bytes
            : 0;
    if (sampled.gpu_available &&
        sampled.gpu_available_bytes != expected_gpu_available) {
        std::cerr << "DXGI resource sampling was internally inconsistent\n";
        return 23;
    }

    const auto manual = ohmymeme::suggestion_build_policy({}, true);
    if (manual.load != ohmymeme::SuggestionBuildLoad::high_performance ||
        manual.inter_item_delay.count() != 0 || manual.retry_delay.count() != 0) {
        std::cerr << "manual full rebuild is not high-performance\n";
        return 1;
    }

    const auto background = ohmymeme::suggestion_build_policy({}, false);
    if (background.load != ohmymeme::SuggestionBuildLoad::balanced ||
        background.inter_item_delay.count() <= 0) {
        std::cerr << "background build is not throttled\n";
        return 2;
    }

    const auto interactive = ohmymeme::suggestion_build_policy(
        ohmymeme::SuggestionBuildEnvironment{false, false, false, true}, true);
    if (interactive.load != ohmymeme::SuggestionBuildLoad::balanced ||
        interactive.inter_item_delay.count() <= 0) {
        std::cerr << "visible interactive UI did not lower build load\n";
        return 4;
    }

    const auto battery_paused = ohmymeme::suggestion_build_policy(
        ohmymeme::SuggestionBuildEnvironment{true, false, false}, true);
    if (battery_paused.load != ohmymeme::SuggestionBuildLoad::paused ||
        battery_paused.retry_delay.count() <= 0) {
        std::cerr << "battery power did not pause manual full rebuild\n";
        return 3;
    }
    for (const auto environment : {
             ohmymeme::SuggestionBuildEnvironment{false, true, false},
             ohmymeme::SuggestionBuildEnvironment{false, false, true},
         }) {
        const auto throttled =
            ohmymeme::suggestion_build_policy(environment, true);
        if (throttled.load != ohmymeme::SuggestionBuildLoad::balanced ||
            throttled.inter_item_delay.count() <= 0 ||
            throttled.retry_delay.count() != 0) {
            std::cerr << "manual full rebuild did not throttle foreground load\n";
            return 3;
        }
    }
    for (int iteration = 0; iteration < 1000; ++iteration) {
        ohmymeme::SuggestionRuntimeReleaseController controller;
        std::atomic<int> releases = 0;
        controller.begin_build();
        std::thread requester([&] {
            if (controller.request_release([&] { ++releases; }) !=
                ohmymeme::SuggestionRuntimeReleaseResult::release_pending) {
                releases = -100;
            }
        });
        requester.join();
        if (!controller.cancel_requested() || releases.load() != 0) {
            std::cerr << "in-flight release did not remain pending\n";
            return 5;
        }
        controller.finish_build([&] { ++releases; });
        if (releases.load() != 1 || controller.release_pending()) {
            std::cerr << "build owner did not release exactly once\n";
            return 6;
        }
        if (controller.request_release([&] { ++releases; }) !=
                ohmymeme::SuggestionRuntimeReleaseResult::released ||
            releases.load() != 2) {
            std::cerr << "idle runtime release did not complete synchronously\n";
            return 7;
        }
    }
    {
        ohmymeme::SuggestionRuntimeReleaseController controller;
        std::atomic_bool running = true;
        std::atomic_bool cleanup_running = false;
        bool release_observed_running = true;
        bool release_observed_cleanup = false;
        controller.begin_build();
        ohmymeme::finish_suggestion_build(
            running, cleanup_running, controller, [&] {
                release_observed_running = running.load();
                release_observed_cleanup = cleanup_running.load();
            });
        if (running || cleanup_running || release_observed_running ||
            !release_observed_cleanup) {
            std::cerr << "build remained active while runtime release began\n";
            return 8;
        }
    }
    return 0;
}
