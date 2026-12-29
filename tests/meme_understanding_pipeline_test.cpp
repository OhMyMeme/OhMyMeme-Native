#include "ohmymeme/meme_understanding_pipeline.h"

#include <filesystem>
#include <iostream>

int main() {
    int ocr_calls = 0;
    int visual_calls = 0;
    int vlm_calls = 0;
    int fusion_calls = 0;
    ohmymeme::MemeUnderstandingProviders providers;
    providers.ocr = [&](const auto&, const auto&) {
        ++ocr_calls;
        return ohmymeme::OcrResult{{{"笑死", 0.96F, {0, 0, 10, 10}}},
                                   0.96F, {1.0F, 0.0F}};
    };
    providers.visual = [&](const auto&, const auto&) {
        ++visual_calls;
        return ohmymeme::VisualUnderstanding{{"大笑", "捂脸"},
                                             "人物捂脸大笑", 0.91F,
                                             {0.0F, 1.0F, 0.0F}};
    };
    providers.vlm = [&](const auto&, const auto&, const auto&) {
        ++vlm_calls;
        ohmymeme::SemanticDocument result;
        result.actions = {"大笑"};
        result.emotions = {"无语"};
        result.intents = {"反讽"};
        result.network_meaning = "表面大笑，适合表达无语或反讽";
        result.contexts = {"看到离谱内容时阴阳回应"};
        result.negative_contexts = {"认真安慰"};
        result.semantic_phrases = {"真有你的"};
        result.confidence = 0.88F;
        return result;
    };
    providers.fuse = [&](const auto& ocr, const auto& visual,
                         const auto& detailed) {
        ++fusion_calls;
        ohmymeme::SemanticDocument result;
        result.ocr_text = ocr.lines.empty() ? std::string()
                                            : ocr.lines.front().text;
        result.visual_description = visual.description;
        result.network_meaning = detailed.network_meaning;
        result.emotions = {"好笑", "无语"};
        result.contexts = {"看到离谱内容", "阴阳回应"};
        result.confidence = 0.90F;
        result.context_embedding = {0.0F, 0.0F, 1.0F, 0.0F};
        result.fused_embedding = {0.25F, 0.25F, 0.25F, 0.25F};
        return ohmymeme::SemanticFusionResult{
            std::move(result),
            ocr.embedding.empty() ? std::vector<float>{1.0F, 0.0F}
                                  : ocr.embedding};
    };

    ohmymeme::MemeUnderstandingPipeline pipeline(
        "pipeline-v2", "ocr-v6|siglip2|qwen3-vl-4b|bge-m3", providers);
    const ohmymeme::MemeUnderstandingRequest request{
        7, "hash-7", L"meme.gif", {0, 2, 5}, true};
    const auto result = pipeline.understand(request);
    if (!result.ok || result.cache_identity !=
                          "hash-7|pipeline-v2|ocr-v6|siglip2|qwen3-vl-4b|bge-m3" ||
        result.document.ocr_text != "笑死" ||
        result.document.contexts.size() != 2 || ocr_calls != 1 ||
        visual_calls != 1 || vlm_calls != 0 || fusion_calls != 1 ||
        result.vectors.ocr != std::vector<float>({1.0F, 0.0F}) ||
        result.vectors.visual !=
            std::vector<float>({0.0F, 1.0F, 0.0F}) ||
        result.vectors.context !=
            std::vector<float>({0.0F, 0.0F, 1.0F, 0.0F}) ||
        result.vectors.fused !=
            std::vector<float>({0.25F, 0.25F, 0.25F, 0.25F})) {
        std::cerr << "high confidence multimodal fusion failed\n";
        return 1;
    }

    providers.visual = [&](const auto&, const auto&) {
        ++visual_calls;
        return ohmymeme::VisualUnderstanding{{"严肃"}, "人物严肃", 0.42F,
                                             {0.0F, 0.5F, 0.5F}};
    };
    ohmymeme::MemeUnderstandingPipeline conflict_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto conflict = conflict_pipeline.understand(request);
    if (!conflict.ok || vlm_calls != 1 ||
        conflict.document.network_meaning.find("反讽") == std::string::npos) {
        std::cerr << "low confidence VLM escalation failed\n";
        return 2;
    }

    ohmymeme::MemeUnderstandingPipeline unavailable(
        "pipeline-v2", "unavailable-model-contract", {});
    const auto skipped = unavailable.understand(request);
    if (skipped.ok || skipped.failure_reason != "model_contract_unavailable") {
        std::cerr << "missing model contract did not fail closed\n";
        return 3;
    }

    const auto progress = conflict_pipeline.progress();
    if (progress.stage != ohmymeme::IndexBuildStage::ready ||
        progress.models_resident) {
        std::cerr << "pipeline did not release providers after build\n";
        return 4;
    }

    const auto animated_fixture = std::filesystem::path(TEST_FIXTURE_ROOT) /
                                  L"cache" / L"b.gif";
    const auto selected = ohmymeme::select_meme_key_frames(animated_fixture, 5);
    if (selected.frame_count < 2 || selected.indices.empty() ||
        selected.indices.front() != 0 ||
        selected.indices.back() != selected.frame_count - 1 ||
        selected.indices.size() > 5 || !selected.includes_difference_frame) {
        std::cerr << "native animated frame selection failed count="
                  << selected.frame_count << " difference="
                  << selected.includes_difference_frame << " indices=";
        for (const auto index : selected.indices) {
            std::cerr << index << ',';
        }
        std::cerr << '\n';
        return 5;
    }

    providers.ocr = [&](const auto&, const auto& frames) {
        ++ocr_calls;
        if (frames != std::vector<std::size_t>({0, 2, 4})) {
            throw std::runtime_error("automatic_frame_selection_missing");
        }
        return ohmymeme::OcrResult{{{"收到", 0.92F, {0, 0, 8, 8}}},
                                   0.92F, {1.0F, 0.0F}};
    };
    providers.visual = [&](const auto&, const auto& frames) {
        ++visual_calls;
        if (frames != std::vector<std::size_t>({0, 2, 4})) {
            throw std::runtime_error("automatic_frame_selection_missing");
        }
        return ohmymeme::VisualUnderstanding{{"拒绝"}, "人物摇头拒绝", 0.93F,
                                             {0.0F, 1.0F, 0.0F}};
    };
    providers.frames = [](const auto&, std::size_t) {
        return ohmymeme::FrameSelection{{0, 2, 4}, 5, true};
    };
    ohmymeme::MemeUnderstandingPipeline automatic_frames(
        "pipeline-v2", "contract-v2", providers);
    auto automatic_request = request;
    automatic_request.frame_indices.clear();
    const auto automatic = automatic_frames.understand(automatic_request);
    if (!automatic.ok || vlm_calls != 2) {
        std::cerr << "automatic frames or OCR/visual conflict escalation failed\n";
        return 6;
    }

    providers.ocr = [&](const auto&, const auto&) {
        ++ocr_calls;
        return ohmymeme::OcrResult{};
    };
    providers.visual = [&](const auto&, const auto&) {
        ++visual_calls;
        return ohmymeme::VisualUnderstanding{{"happy"}, "smiling reaction",
                                             0.94F,
                                             {0.0F, 1.0F, 0.0F}};
    };
    const auto vlm_before_no_text = vlm_calls;
    ohmymeme::MemeUnderstandingPipeline no_text_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto no_text = no_text_pipeline.understand(request);
    if (!no_text.ok || vlm_calls != vlm_before_no_text) {
        std::cerr << "no-text high-confidence image unnecessarily used VLM\n";
        return 61;
    }

    ohmymeme::SemanticDocument default_document;
    const ohmymeme::OcrResult default_ocr{
        {{"收到", 0.92F, {0, 0, 8, 8}}}, 0.92F, {}};
    const ohmymeme::VisualUnderstanding default_visual{
        {"拒绝", "摇头"}, "人物摇头拒绝", 0.93F, {}};
    ohmymeme::complete_semantic_defaults(default_document, default_ocr,
                                         default_visual);
    if (default_document.visual_description != "人物摇头拒绝" ||
        default_document.network_meaning != "人物摇头拒绝" ||
        default_document.contexts != std::vector<std::string>({"拒绝", "摇头"}) ||
        default_document.semantic_phrases !=
            std::vector<std::string>({"拒绝", "摇头", "收到"}) ||
        !default_document.actions.empty() ||
        std::abs(default_document.confidence - 0.92F) > 0.001F) {
        std::cerr << "semantic defaults diverged from pipeline behavior\n";
        return 611;
    }

    providers.visual = [&](const auto&, const auto&) {
        ++visual_calls;
        return ohmymeme::VisualUnderstanding{{"疑惑", "看不懂"},
                                             "人物疑惑地看着画面", 0.42F,
                                             {0.0F, 0.5F, 0.5F}};
    };
    providers.vlm = [&](const auto&, const auto&, const auto&)
        -> ohmymeme::SemanticDocument {
        ++vlm_calls;
        throw std::runtime_error("vlm_output_invalid");
    };
    ohmymeme::MemeUnderstandingPipeline invalid_vlm_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto invalid_vlm = invalid_vlm_pipeline.understand(request);
    if (invalid_vlm.ok || invalid_vlm.failure_reason != "vlm_output_invalid" ||
        invalid_vlm_pipeline.progress().failures != 1) {
        std::cerr << "invalid required VLM output was silently degraded\n";
        return 62;
    }

    for (const auto* reason : {"vlm_input_too_long",
                               "vlm_resource_exhausted",
                               "input_ids size (2113) + current sequence "
                               "length (0) exceeds max length (1024)"}) {
        providers.vlm = [reason, &vlm_calls](const auto&, const auto&,
                                             const auto&)
            -> ohmymeme::SemanticDocument {
            ++vlm_calls;
            throw std::runtime_error(reason);
        };
        ohmymeme::MemeUnderstandingPipeline optional_vlm_pipeline(
            "pipeline-v2", "contract-v2", providers);
        const auto optional_vlm = optional_vlm_pipeline.understand(request);
        if (optional_vlm.ok || optional_vlm.failure_reason != reason ||
            optional_vlm_pipeline.progress().failures != 1) {
            std::cerr << "required VLM failure was silently degraded\n";
            return 63;
        }
    }

    int exhausted_vlm_calls = 0;
    providers.vlm = [&](const auto&, const auto&, const auto&)
        -> ohmymeme::SemanticDocument {
        ++exhausted_vlm_calls;
        throw std::runtime_error("vlm_resource_exhausted");
    };
    ohmymeme::MemeUnderstandingPipeline exhausted_vlm_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto exhausted_batch = exhausted_vlm_pipeline.understand_batch(
        {request, request}, false);
    if (exhausted_batch.size() != 2 || exhausted_batch[0].ok ||
        exhausted_batch[1].ok || exhausted_vlm_calls != 2) {
        std::cerr << "resource-exhausted VLM was silently degraded\n";
        return 65;
    }

    int batch_releases = 0;
    providers.release_models = [&] { ++batch_releases; };
    providers.vlm = [&](const auto&, const auto&, const auto&) {
        ++vlm_calls;
        ohmymeme::SemanticDocument result;
        result.network_meaning = "batch";
        result.contexts = {"batch"};
        return result;
    };
    ohmymeme::MemeUnderstandingPipeline batch_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto batch = batch_pipeline.understand_batch(
        {automatic_request, automatic_request});
    const auto batch_progress = batch_pipeline.progress();
    if (batch.size() != 2 || !batch[0].ok || !batch[1].ok ||
        batch_progress.stage != ohmymeme::IndexBuildStage::ready ||
        batch_progress.items_done != 2 || batch_progress.items_total != 2 ||
        batch_releases != 1) {
        std::cerr << "bounded batch progress or release contract failed\n";
        return 7;
    }

    int finished_items = 0;
    const auto previous_fuse = providers.fuse;
    providers.fuse = [&](const auto& ocr, const auto& visual,
                         const auto& detailed) {
        auto result = previous_fuse(ocr, visual, detailed);
        ++finished_items;
        return result;
    };
    providers.cancelled = [&] { return finished_items >= 1; };
    ohmymeme::MemeUnderstandingPipeline cancel_pipeline(
        "pipeline-v2", "contract-v2", providers);
    const auto cancelled = cancel_pipeline.understand_batch(
        {automatic_request, automatic_request, automatic_request}, false);
    if (cancelled.size() != 3 || !cancelled[0].ok || cancelled[1].ok ||
        cancelled[2].ok ||
        cancelled[1].failure_reason != "embedding_build_cancelled" ||
        cancelled[2].failure_reason != "embedding_build_cancelled") {
        std::cerr << "cancelled batch did not stop after the current image\n";
        return 64;
    }
    return 0;
}
