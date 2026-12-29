#include "ohmymeme/settings_api.h"

#include <filesystem>
#include <fstream>
#include <string>

namespace {

nlohmann::json dispatch(ohmymeme::BridgeDispatcher& bridge,
                        const std::string& method,
                        nlohmann::json args = nlohmann::json::array()) {
    return nlohmann::json::parse(bridge.dispatch(
        nlohmann::json{{"id", 1},
                       {"method", method},
                       {"args", std::move(args)}}
            .dump()));
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeSuggestionSettingsTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    ohmymeme::SettingsStore store(root / L"config.json");
    ohmymeme::BridgeDispatcher bridge;
    int deletes = 0;
    int rebuilds = 0;
    int cancels = 0;
    int stops = 0;
    int resource_rechecks = 0;
    int releases = 0;
    int settings_changes = 0;
    ohmymeme::SettingsApiCallbacks callbacks;
    callbacks.delete_suggestion_model = [&] {
        ++deletes;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.rebuild_suggestion_index = [&] {
        ++rebuilds;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.get_suggestion_model_progress = [] {
        return nlohmann::json{{"status", "downloading"},
                              {"bytes_done", 7},
                              {"bytes_total", 14},
                              {"build_stage", "ocr"},
                              {"resource_state", "waiting_for_gpu"},
                              {"phase_items_done", 3},
                              {"phase_items_total", 8},
                              {"qwen_required", 5},
                              {"qwen_completed", 2},
                              {"commit_available_bytes", 6000000000ULL},
                              {"commit_required_bytes", 7000000000ULL},
                              {"gpu_available_bytes", 3000000000ULL},
                              {"gpu_required_bytes", 4000000000ULL},
                              {"resource_retry_count", 3},
                              {"waiting_reason", "waiting_for_gpu"},
                              {"execution_provider", "directml"},
                              {"models_resident", true},
                              {"failures", 2},
                              {"items_done", 9},
                              {"items_total", 14},
                              {"remaining", 5},
                              {"items_per_minute", 18.5},
                              {"current_file", "fixture.webp"},
                              {"multimodal_contract", "fixture-contract"},
                              {"multimodal_active_version", "fixture-v2"},
                              {"model_asset_status", "ready"},
                              {"model_asset_bytes", 4200000000ULL},
                              {"configured_multimodal_contract",
                               "fixture-assets"},
                              {"diagnostics",
                               {{"foreground_wakes", 1},
                                {"editor_accepts", 2},
                                {"recovery_successes", 3},
                                {"control_rejections", 4},
                                {"text_events", 5},
                                {"watchdog_recoveries", 6},
                                {"triggers", 7},
                                {"empty_candidates", 8},
                                {"stale_revisions", 9},
                                {"no_targets", 10},
                                {"no_text_events", 11},
                                {"no_triggers", 12},
                                {"recall_empty", 13},
                                {"filtered_empty", 14},
                                {"show_failed", 15},
                                {"shown", 16},
                                {"insert_failed", 17}}},
                              {"dictionary_counts",
                               {{"manual", 1},
                                {"dynamic", 2},
                                {"default", 13200},
                                {"semantic", 3}}}};
    };
    callbacks.cancel_suggestion_model_download = [&] {
        ++cancels;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.stop_suggestion_index_build = [&] {
        ++stops;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.recheck_suggestion_build_resources = [&] {
        ++resource_rechecks;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.release_suggestion_model_memory = [&] {
        ++releases;
        return nlohmann::json{{"ok", true}};
    };
    callbacks.suggestion_settings_changed = [&](bool, bool) { ++settings_changes; };
    ohmymeme::bind_settings_api(bridge, store, callbacks);
    const auto defaults = dispatch(bridge, "get_settings").at("result");
    if (!defaults.contains("smart_suggestion_enabled") ||
        !defaults.contains("qq_native_suggestion_disabled") ||
        !defaults.contains("wechat_native_suggestion_disabled") ||
        !defaults.contains("suggestion_model_id") ||
        !defaults.contains("suggestion_index_state") ||
        !defaults.contains("suggestion_trigger_strategy") ||
        defaults.at("smart_suggestion_enabled") != false ||
        defaults.at("qq_native_suggestion_disabled") != false ||
        defaults.at("wechat_native_suggestion_disabled") != false ||
        defaults.at("suggestion_model_id") != "" ||
        defaults.at("suggestion_index_state") != "not_ready" ||
        defaults.at("suggestion_trigger_strategy") != "balanced") {
        return 1;
    }

    const auto rejected = dispatch(
        bridge, "save_settings",
        {{{"smart_suggestion_enabled", true},
          {"qq_native_suggestion_disabled", false},
          {"wechat_native_suggestion_disabled", false}}});
    if (rejected.at("ok") != true ||
        rejected.at("result").at("ok") != false ||
        rejected.at("result").at("error") !=
            "native_suggestion_confirmation_required" ||
        store.get().at("smart_suggestion_enabled") != false) {
        return 2;
    }

    const auto saved = dispatch(
        bridge, "save_settings",
        {{{"smart_suggestion_enabled", true},
          {"qq_native_suggestion_disabled", true},
          {"wechat_native_suggestion_disabled", false},
          {"suggestion_trigger_strategy", "aggressive"},
          {"suggestion_model_id", "fixture-model"},
          {"suggestion_index_state", "ready"}}});
    if (saved.at("ok") != true || saved.at("result") != nullptr ||
        store.get().at("smart_suggestion_enabled") != true ||
        store.get().at("qq_native_suggestion_disabled") != true ||
        store.get().at("wechat_native_suggestion_disabled") != false ||
        store.get().at("suggestion_trigger_strategy") != "aggressive" ||
        store.get().at("suggestion_model_id") != "fixture-model" ||
        store.get().at("suggestion_index_state") != "ready") {
        return 3;
    }

    const auto invalid_strategy = dispatch(
        bridge, "save_settings",
        {{{"suggestion_trigger_strategy", "unsupported"}}});
    if (invalid_strategy.at("ok") != true ||
        invalid_strategy.at("result").at("ok") != false ||
        invalid_strategy.at("result").at("error") !=
            "invalid_suggestion_trigger_strategy" ||
        store.get().at("suggestion_trigger_strategy") != "aggressive") {
        return 7;
    }

    const auto delete_result =
        dispatch(bridge, "delete_suggestion_model").at("result");
    const auto rebuild_result =
        dispatch(bridge, "rebuild_suggestion_index").at("result");
    const auto progress =
        dispatch(bridge, "get_suggestion_model_progress").at("result");
    const auto cancel_result =
        dispatch(bridge, "cancel_suggestion_model_download").at("result");
    const auto stop_result =
        dispatch(bridge, "stop_suggestion_index_build").at("result");
    const auto recheck_result =
        dispatch(bridge, "recheck_suggestion_build_resources").at("result");
    const auto release_result =
        dispatch(bridge, "release_suggestion_model_memory").at("result");
    if (delete_result.at("ok") != true ||
        rebuild_result.at("ok") != true ||
        progress.at("status") != "downloading" ||
        progress.at("bytes_done") != 7 || progress.at("bytes_total") != 14 ||
        progress.at("build_stage") != "ocr" ||
        progress.at("resource_state") != "waiting_for_gpu" ||
        progress.at("phase_items_done") != 3 ||
        progress.at("phase_items_total") != 8 ||
        progress.at("qwen_required") != 5 ||
        progress.at("qwen_completed") != 2 ||
        progress.at("commit_available_bytes") != 6000000000ULL ||
        progress.at("commit_required_bytes") != 7000000000ULL ||
        progress.at("gpu_available_bytes") != 3000000000ULL ||
        progress.at("gpu_required_bytes") != 4000000000ULL ||
        progress.at("resource_retry_count") != 3 ||
        progress.at("waiting_reason") != "waiting_for_gpu" ||
        progress.at("execution_provider") != "directml" ||
        progress.at("models_resident") != true ||
        progress.at("items_done") != 9 || progress.at("items_total") != 14 ||
        progress.at("remaining") != 5 ||
        progress.at("items_per_minute") != 18.5 ||
        progress.at("current_file") != "fixture.webp" ||
        progress.at("multimodal_contract") != "fixture-contract" ||
        progress.at("multimodal_active_version") != "fixture-v2" ||
        progress.at("model_asset_status") != "ready" ||
        progress.at("model_asset_bytes") != 4200000000ULL ||
        progress.at("configured_multimodal_contract") !=
            "fixture-assets" ||
        progress.at("diagnostics").at("foreground_wakes") != 1 ||
        progress.at("diagnostics").at("editor_accepts") != 2 ||
        progress.at("diagnostics").at("recovery_successes") != 3 ||
        progress.at("diagnostics").at("control_rejections") != 4 ||
        progress.at("diagnostics").at("text_events") != 5 ||
        progress.at("diagnostics").at("watchdog_recoveries") != 6 ||
        progress.at("diagnostics").at("triggers") != 7 ||
        progress.at("diagnostics").at("empty_candidates") != 8 ||
        progress.at("diagnostics").at("stale_revisions") != 9 ||
        progress.at("diagnostics").at("no_targets") != 10 ||
        progress.at("diagnostics").at("no_text_events") != 11 ||
        progress.at("diagnostics").at("no_triggers") != 12 ||
        progress.at("diagnostics").at("recall_empty") != 13 ||
        progress.at("diagnostics").at("filtered_empty") != 14 ||
        progress.at("diagnostics").at("show_failed") != 15 ||
        progress.at("diagnostics").at("shown") != 16 ||
        progress.at("diagnostics").at("insert_failed") != 17 ||
        progress.at("dictionary_counts").at("default") != 13200 ||
        cancel_result.at("ok") != true || stop_result.at("ok") != true ||
        recheck_result.at("ok") != true ||
        release_result.at("ok") != true || deletes != 1 || rebuilds != 1 ||
        cancels != 1 || stops != 1 || resource_rechecks != 1 || releases != 1 ||
        settings_changes != 1) {
        return 4;
    }

    const auto reset = dispatch(bridge, "reset_settings").at("result");
    if (reset.at("smart_suggestion_enabled") != false ||
        reset.at("qq_native_suggestion_disabled") != false ||
        reset.at("wechat_native_suggestion_disabled") != false ||
        reset.at("suggestion_trigger_strategy") != "balanced" ||
        reset.at("suggestion_model_id") != "" ||
        reset.at("suggestion_index_state") != "not_ready") {
        return 5;
    }

    const auto html_path = std::filesystem::path(TEST_WEBUI_ROOT) /
                           L"settings.html";
    std::ifstream html_input(html_path, std::ios::binary);
    const std::string html((std::istreambuf_iterator<char>(html_input)),
                           std::istreambuf_iterator<char>());
    for (const auto* required : {
             "s-smart-suggestion", "s-qq-native-disabled",
             "s-wechat-native-disabled", "s-suggestion-trigger-strategy",
             "suggestion_trigger_strategy", "suggestion-model-status",
             "suggestion-index-status",
             "function renderSuggestionModelState",
             "async function deleteSuggestionModel",
             "async function rebuildSuggestionIndex",
             "async function pollSuggestionModelProgress",
             "async function cancelSuggestionModelDownload",
             "async function stopSuggestionIndexBuild",
             "async function recheckSuggestionBuildResources",
             "async function releaseSuggestionModelMemory",
             "suggestion-build-stage", "suggestion-execution-provider",
             "suggestion-build-load",
             "suggestion-resource-state", "suggestion-resource-memory",
             "suggestion-quality-gate", "suggestion-quality-metrics",
             "suggestion-dictionary-counts",
             "items_per_minute", "remaining", "current_file", "failures",
             "quality_dataset_version", "recall_at_5",
             "mean_reciprocal_rank", "false_trigger_rate",
             "suggestion-model-progress", "不修改 QQ/微信配置",
             "重新检查资源",
             "不记录聊天原文",
         }) {
        if (html.find(required) == std::string::npos) {
            return 6;
        }
    }

    const auto main_path = std::filesystem::path(TEST_SOURCE_ROOT) / L"main.cpp";
    std::ifstream main_input(main_path, std::ios::binary);
    const std::string main_text((std::istreambuf_iterator<char>(main_input)),
                                std::istreambuf_iterator<char>());
    if (main_text.find("embedding_index_dirty = false") == std::string::npos ||
        main_text.find("should_start_suggestion_index_build") ==
            std::string::npos ||
        main_text.find("runtime_release_controller.begin_build()") ==
            std::string::npos ||
        main_text.find("runtime_release_controller.request_release") ==
            std::string::npos ||
        main_text.find("finish_suggestion_build") ==
            std::string::npos ||
        main_text.find("\"release_pending\"") == std::string::npos ||
        main_text.find("multimodal_index_store->heartbeat") ==
            std::string::npos ||
        main_text.find("latest_build_status") == std::string::npos ||
        main_text.find("\"asset_state\"") == std::string::npos ||
        main_text.find("\"session_state\"") == std::string::npos ||
        main_text.find("\"candidate_state\"") == std::string::npos ||
        main_text.find("\"published_state\"") == std::string::npos ||
        main_text.find("\"state_source\"") == std::string::npos ||
        main_text.find("\"resource_state\"") == std::string::npos ||
        main_text.find("\"phase_items_done\"") == std::string::npos ||
        main_text.find("\"qwen_required\"") == std::string::npos ||
        main_text.find("\"commit_available_bytes\"") == std::string::npos ||
        main_text.find("\"gpu_available_bytes\"") == std::string::npos ||
        main_text.find("recheck_suggestion_build_resources") ==
            std::string::npos ||
        main_text.find("validate_model()") != std::string::npos) {
        return 7;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
