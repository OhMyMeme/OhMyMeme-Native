#include "ohmymeme/database.h"
#include "ohmymeme/embedding_index.h"

#include <chrono>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace {

void write_bytes(const std::filesystem::path& path, const std::string& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << value;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 5 &&
        (std::string(argv[1]) == "--suggestion-probe" ||
         std::string(argv[1]) == "--third-round-probe")) {
        const auto index_path = std::filesystem::path(argv[2]);
        const auto model_directory = std::filesystem::path(argv[3]);
        const auto memes_path = std::filesystem::path(argv[4]);
        const auto contract = ohmymeme::default_embedding_model_contract();
        auto callbacks = ohmymeme::create_onnxruntime_embedding_callbacks(
            model_directory, contract);
        ohmymeme::EmbeddingIndex index(index_path, model_directory, contract,
                                       std::move(callbacks));
        const auto state = index.validate_model();
        if (state.status != ohmymeme::EmbeddingModelStatus::ready) {
            std::cerr << "model=" << state.error << '\n';
            return 91;
        }
        ohmymeme::Database database(memes_path);
        const auto third_round = std::string(argv[1]) == "--third-round-probe";
        const std::vector<std::pair<std::string, std::wstring>> queries =
            third_round
                ? std::vector<std::pair<std::string, std::wstring>>{
                      {"thanks", L"表达感谢 鞠躬 双手合十 说谢谢的表情包"},
                      {"hug", L"两个人拥抱 抱抱 贴贴的表情包"},
                      {"comfort", L"表达安慰 别哭 不难过 没事的表情包"},
                      {"care", L"表达安慰 别哭 不难过 没事的表情包"},
                      {"question", L"满脸问号 困惑 不明白的表情包"}}
                : std::vector<std::pair<std::string, std::wstring>>{
                      {"thanks_raw", L"谢谢"},
                      {"thanks_intent", L"表达感谢 感激 致谢的表情包"},
                      {"thanks_text", L"图片文字是谢谢的表情包"},
                      {"thanks_sentence", L"一张表达感谢和谢谢的表情包"},
                      {"thanks_negative", L"表达辱骂 讽刺 拒绝 生气 讨厌 竖中指的表情包"},
                      {"happy_intent", L"表达开心 高兴 喜悦 笑的表情包"},
                      {"received_raw", L"收到"},
                      {"received_text", L"图片文字是收到的表情包"},
                      {"received_intent", L"表达收到 明白 确认的表情包"},
                      {"received_gesture", L"点头 表示明白 收到消息 确认的表情包"},
                      {"received_reply", L"回复对方好的 收到 明白了的表情包"},
                      {"received_negative", L"表达拒绝 反对 疑问 生气 讽刺的表情包"}};
        for (const auto& [label, query] : queries) {
            std::cout << "QUERY\t" << label << '\n';
            for (const auto& match : index.search_text(query, 1000, -1.0F)) {
                const auto row = database.get_by_id(match.meme_id);
                const auto filename = row.is_null()
                                          ? std::string()
                                          : row.value("filename", std::string());
                const auto original =
                    row.is_null()
                        ? std::string()
                        : row.value("original_name", std::string());
                std::cout << match.meme_id << '\t' << match.score << '\t'
                          << filename << '\t' << original << '\n';
            }
        }
        return 0;
    }
    if (argc == 5 && std::string(argv[1]) == "--runtime-probe") {
        auto contract = ohmymeme::default_embedding_model_contract();
        const auto model = std::filesystem::path(argv[2]);
        const auto vocab = std::filesystem::path(argv[3]);
        contract.model_filename = model.filename();
        contract.vocab_filename = vocab.filename();
        auto callbacks = ohmymeme::create_onnxruntime_embedding_callbacks(
            model.parent_path(), contract);
        const auto dimension = callbacks.probe_dimension(model, vocab);
        const auto text = callbacks.embed_text(L"开心大笑");
        const auto image = callbacks.embed_image(argv[4]);
        std::cout << "dimension=" << dimension
                  << " text=" << text.size()
                  << " image=" << image.size() << '\n';
        const auto result =
            dimension == 512 && text.size() == 512 && image.size() == 512
                ? 0
                : 90;
        return result;
    }
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeEmbeddingIndexTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"model");

    auto contract = ohmymeme::default_embedding_model_contract();
    contract.model_id = "fixture-model-v1";
    contract.model_filename = L"fixture.onnx";
    contract.vocab_filename = L"vocab.txt";
    contract.model_sha256 = ohmymeme::sha256_bytes("model-v1");
    contract.vocab_sha256 = ohmymeme::sha256_bytes("vocab-v1");
    contract.model_size = 0;
    contract.dimension = 3;

    int probes = 0;
    int image_calls = 0;
    int text_calls = 0;
    int release_calls = 0;
    bool runtime_resident = false;
    std::size_t probe_dimension = 3;
    bool probe_corrupt = false;
    bool block_images = false;
    ohmymeme::EmbeddingIndexCallbacks callbacks;
    callbacks.probe_dimension = [&](const auto&, const auto&) {
        ++probes;
        runtime_resident = true;
        if (probe_corrupt) {
            throw std::runtime_error("corrupt");
        }
        return probe_dimension;
    };
    callbacks.embed_image = [&](const auto& path) {
        ++image_calls;
        runtime_resident = true;
        while (block_images) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return path.filename() == L"b.png"
                   ? std::vector<float>{0.0F, 1.0F, 0.0F}
                   : std::vector<float>{1.0F, 0.0F, 0.0F};
    };
    callbacks.embed_text = [&](const std::wstring&) {
        ++text_calls;
        runtime_resident = true;
        return std::vector<float>{1.0F, 0.0F, 0.0F};
    };
    callbacks.release_runtime = [&] {
        ++release_calls;
        runtime_resident = false;
    };
    callbacks.execution_provider = [] { return std::string("cpu"); };
    callbacks.runtime_resident = [&] { return runtime_resident; };

    ohmymeme::EmbeddingIndex missing(root / L"index.db", root / L"model",
                                     contract, callbacks, 1);
    if (missing.validate_model().status !=
        ohmymeme::EmbeddingModelStatus::missing) {
        return 1;
    }

    write_bytes(root / L"model" / L"fixture.onnx", "wrong");
    write_bytes(root / L"model" / L"vocab.txt", "vocab-v1");
    if (missing.validate_model().status !=
        ohmymeme::EmbeddingModelStatus::hash_error) {
        return 2;
    }

    write_bytes(root / L"model" / L"fixture.onnx", "model-v1");
    probe_dimension = 4;
    if (missing.validate_model().status !=
        ohmymeme::EmbeddingModelStatus::dimension_mismatch) {
        return 3;
    }

    probe_dimension = 3;
    probe_corrupt = true;
    if (missing.validate_model().status !=
        ohmymeme::EmbeddingModelStatus::corrupt) {
        return 4;
    }
    probe_corrupt = false;
    if (missing.validate_model().status !=
            ohmymeme::EmbeddingModelStatus::ready ||
        probes < 3) {
        return 5;
    }

    missing.start();
    if (!missing.enqueue_image({1, "hash-a", root / L"a.png"}) ||
        !missing.wait_for_idle(std::chrono::seconds(2))) {
        return 6;
    }
    const auto first = missing.get(1);
    if (!first || first->file_hash != "hash-a" || first->values.size() != 3 ||
        image_calls != 1) {
        return 7;
    }

    if (!missing.enqueue_image({1, "hash-a", root / L"a.png"}) ||
        !missing.wait_for_idle(std::chrono::seconds(2)) || image_calls != 1) {
        return 8;
    }
    if (!missing.enqueue_image({1, "hash-b", root / L"b.png"}) ||
        !missing.wait_for_idle(std::chrono::seconds(2)) || image_calls != 2 ||
        missing.get(1)->file_hash != "hash-b") {
        return 9;
    }

    if (!missing.enqueue_image({2, "hash-c", root / L"a.png"}) ||
        !missing.wait_for_idle(std::chrono::seconds(2))) {
        return 10;
    }
    const auto ranked = missing.search_text(L"开心", 6, 0.2F);
    if (ranked.size() != 1 || ranked.at(0).meme_id != 2 || text_calls != 1) {
        return 11;
    }
    if (!missing.search_text(L"开心", 6, 1.1F).empty()) {
        return 12;
    }
    missing.remove(2);
    if (missing.get(2)) {
        return 13;
    }

    block_images = true;
    if (!missing.enqueue_image({3, "hash-d", root / L"a.png"}) ||
        !missing.enqueue_image({4, "hash-e", root / L"a.png"}) ||
        missing.enqueue_image({5, "hash-f", root / L"a.png"})) {
        return 14;
    }
    missing.cancel_pending();
    block_images = false;
    if (!missing.wait_for_idle(std::chrono::seconds(2)) || missing.get(4)) {
        return 15;
    }
    missing.release_model_memory();
    if (release_calls != 1 || missing.execution_provider() != "cpu" ||
        missing.model_memory_resident()) {
        std::cerr << "embedding runtime release/provider contract failed\n";
        return 121;
    }
    const auto ranked_after_release =
        missing.search_text(L"释放后重新查询", 6, 0.2F);
    if (ranked_after_release.empty() || text_calls != 3 ||
        !missing.model_memory_resident()) {
        std::cerr << "embedding query did not recover after runtime release\n";
        return 122;
    }

    auto v2 = contract;
    v2.model_id = "fixture-model-v2";
    ohmymeme::EmbeddingIndex changed(root / L"index.db", root / L"model", v2,
                                     callbacks, 2);
    if (changed.validate_model().status !=
            ohmymeme::EmbeddingModelStatus::ready ||
        changed.get(1)) {
        return 16;
    }

    int runtime_text_embeds = 0;
    int runtime_text_releases = 0;
    bool runtime_text_resident = false;
    ohmymeme::TextEmbeddingCallbacks runtime_text_callbacks;
    runtime_text_callbacks.embed_text = [&](const std::wstring& text) {
        ++runtime_text_embeds;
        runtime_text_resident = true;
        return text.find(L"笑") != std::wstring::npos
                   ? std::vector<float>{1.0F, 0.0F, 0.0F}
                   : std::vector<float>{0.0F, 1.0F, 0.0F};
    };
    runtime_text_callbacks.release_runtime = [&] {
        ++runtime_text_releases;
        runtime_text_resident = false;
    };
    runtime_text_callbacks.execution_provider = [] { return "cpu"; };
    runtime_text_callbacks.runtime_resident = [&] {
        return runtime_text_resident;
    };
    auto runtime_contract = ohmymeme::default_runtime_text_model_contract();
    runtime_contract.dimension = 3;
    ohmymeme::RuntimeTextIndex runtime_text_index(
        root / L"runtime-text.db", runtime_contract,
        std::move(runtime_text_callbacks));
    runtime_text_index.rebuild({{1, L"笑死 哈哈哈"},
                                {2, L"收到 明白"},
                                {1, L"绷不住了"}});
    if (runtime_text_index.size() != 3 || runtime_text_embeds != 3 ||
        runtime_text_index.model_id() != runtime_contract.model_id) {
        std::cerr << "runtime text index build failed\n";
        return 161;
    }
    const auto runtime_matches =
        runtime_text_index.search(L"笑死我了", 4, 0.2F);
    if (runtime_matches.size() != 1 || runtime_matches.front().meme_id != 1) {
        std::cerr << "runtime text index search failed\n";
        return 162;
    }
    runtime_text_index.release_model_memory();
    if (runtime_text_releases != 1 || runtime_text_index.model_memory_resident()) {
        std::cerr << "runtime text model did not release\n";
        return 163;
    }
    if (runtime_text_index.search(L"收到啦", 4, 0.2F).empty() ||
        !runtime_text_index.model_memory_resident()) {
        std::cerr << "runtime text model did not reload after release\n";
        return 164;
    }

    auto download_contract = contract;
    download_contract.model_filename = L"download.onnx";
    download_contract.vocab_filename = L"download-vocab.txt";
    download_contract.model_sha256 = ohmymeme::sha256_bytes("model-download");
    download_contract.vocab_sha256 = ohmymeme::sha256_bytes("vocab-download");
    download_contract.model_size = 14;
    download_contract.vocab_size = 14;
    std::atomic<bool> hold_download = false;
    ohmymeme::EmbeddingModelManagerCallbacks manager_callbacks;
    manager_callbacks.download_file =
        [&](const std::string& url, const std::filesystem::path& path,
            const std::function<bool(std::uint64_t, std::uint64_t)>& progress) {
            while (hold_download) {
                if (!progress(0, 14)) {
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            write_bytes(path, url == download_contract.model_url
                                  ? "model-download"
                                  : "vocab-download");
            return progress(14, 14);
        };
    ohmymeme::EmbeddingModelManager manager(
        root / L"download-model", download_contract, manager_callbacks);
    if (!manager.start() || !manager.wait(std::chrono::seconds(2))) {
        return 17;
    }
    const auto ready = manager.progress();
    if (ready.status != ohmymeme::EmbeddingProvisionStatus::ready ||
        !std::filesystem::is_regular_file(root / L"download-model" /
                                          L"download.onnx") ||
        !std::filesystem::is_regular_file(root / L"download-model" /
                                          L"download-vocab.txt")) {
        return 18;
    }
    manager.remove_assets();
    if (std::filesystem::exists(root / L"download-model" /
                                L"download.onnx")) {
        return 19;
    }
    hold_download = true;
    if (!manager.start()) {
        return 20;
    }
    manager.cancel();
    hold_download = false;
    if (!manager.wait(std::chrono::seconds(2)) ||
        manager.progress().status !=
            ohmymeme::EmbeddingProvisionStatus::cancelled) {
        return 21;
    }

    ohmymeme::MultimodalIndexStore multimodal(root / L"multimodal.db");
    multimodal.begin_build("build-v1", "pipeline-v2", "contract-v1");
    multimodal.stage(
        {1, "hash-a", "build-v1", "visual", {1.0F, 0.0F, 0.0F}});
    multimodal.stage(
        {1, "hash-a", "build-v1", "ocr", {0.0F, 1.0F, 0.0F}});
    multimodal.stage(
        {1, "hash-a", "build-v1", "context", {0.0F, 0.0F, 1.0F}});
    multimodal.stage(
        {1, "hash-a", "build-v1", "fused", {0.7F, 0.2F, 0.1F}});
    multimodal.stage(
        {1, "hash-a", "build-v1", "runtime_text", {1.0F, 0.0F, 0.0F}});
    multimodal.stage(
        {2, "hash-b", "build-v1", "runtime_text", {0.0F, 1.0F, 0.0F}});
    if (!multimodal.publish("build-v1") ||
        multimodal.active_version() != "build-v1" ||
        !multimodal.get(1, "fused") ||
        multimodal.get(1, "fused")->values.size() != 3) {
        return 22;
    }
    const auto semantic_matches = multimodal.search(
        {0.9F, 0.1F, 0.0F}, {"runtime_text"}, 5, 0.0F);
    if (semantic_matches.size() != 2 ||
        semantic_matches.front().meme_id != 1 ||
        semantic_matches.front().score <= semantic_matches.back().score) {
        std::cerr << "multimodal namespace search is incorrect\n";
        return 221;
    }
    if (!multimodal.search({1.0F, 0.0F}, {"runtime_text"}, 5, -1.0F)
             .empty() ||
        !multimodal.search({1.0F, 0.0F, 0.0F}, {"visual"}, 0, -1.0F)
             .empty()) {
        std::cerr << "multimodal search accepted invalid dimensions or limit\n";
        return 222;
    }

    multimodal.begin_build("build-v2", "pipeline-v2", "contract-v2");
    multimodal.stage(
        {1, "hash-b", "build-v2", "fused", {0.0F, 1.0F, 0.0F}});
    multimodal.fail_build("build-v2", "fixture_failure");
    if (multimodal.active_version() != "build-v1" ||
        multimodal.get(1, "fused")->file_hash != "hash-a") {
        return 23;
    }

    multimodal.begin_build("build-v3", "pipeline-v2", "contract-v3");
    multimodal.stage(
        {1, "hash-c", "build-v3", "fused", {0.0F, 1.0F, 0.0F}});
    if (!multimodal.publish("build-v3") ||
        multimodal.active_version() != "build-v3" ||
        multimodal.get(1, "fused")->file_hash != "hash-c") {
        return 24;
    }
    multimodal.begin_build("build-incomplete", "pipeline-v2",
                           "contract-four-namespaces", 1, 4);
    multimodal.stage({2, "hash-incomplete", "build-incomplete", "visual",
                      {1.0F, 0.0F, 0.0F}});
    if (multimodal.publish("build-incomplete") ||
        multimodal.active_version() != "build-v3") {
        std::cerr << "multimodal publish accepted missing namespaces\n";
        return 241;
    }
    multimodal.fail_build("build-incomplete", "missing_namespaces");

    multimodal.begin_build("build-cross-missing", "pipeline-v2",
                           "contract-four-namespaces", 2, 4,
                           "owner-cross");
    for (const auto* name_space : {"ocr", "visual", "context"}) {
        multimodal.stage({11, "hash-11", "build-cross-missing", name_space,
                          {1.0F, 0.0F, 0.0F}});
    }
    for (const auto* name_space : {"visual", "context", "fused"}) {
        multimodal.stage({12, "hash-12", "build-cross-missing", name_space,
                          {0.0F, 1.0F, 0.0F}});
    }
    if (multimodal.publish("build-cross-missing") ||
        multimodal.active_version() != "build-v3" ||
        multimodal.build_status("build-cross-missing") != "failed" ||
        multimodal.build_failure_reason("build-cross-missing") !=
            "namespace_contract_incomplete") {
        std::cerr << "cross-meme namespace gaps were published\n";
        return 242;
    }

    multimodal.begin_build("build-vlm-missing", "pipeline-v2",
                           "contract-strict-vlm", 1, 4, "owner-vlm");
    multimodal.stage_perception(
        {"build-vlm-missing", 21, "hash-21", "{\"ocr\":true}",
         {0.0F, 1.0F, 0.0F}, true});
    for (const auto* name_space : {"ocr", "visual", "context", "fused"}) {
        multimodal.stage({21, "hash-21", "build-vlm-missing", name_space,
                          {1.0F, 0.0F, 0.0F}});
    }
    if (multimodal.publish("build-vlm-missing") ||
        multimodal.build_failure_reason("build-vlm-missing") !=
            "vlm_contract_incomplete") {
        std::cerr << "multimodal publish accepted a missing required VLM result\n";
        return 243;
    }

    multimodal.begin_build("build-vlm-complete", "pipeline-v2",
                           "contract-strict-vlm", 1, 4, "owner-vlm-2");
    multimodal.stage_perception(
        {"build-vlm-complete", 22, "hash-22", "{\"ocr\":true}",
         {0.0F, 1.0F, 0.0F}, true});
    multimodal.stage_vlm("build-vlm-complete", 22,
                         "{\"network_meaning\":\"完成\"}");
    multimodal.heartbeat(
        "build-vlm-complete", "owner-vlm-2",
        {"complex_understanding", 1, 1, 1, 1, "ready", ""});
    const auto build_progress =
        multimodal.build_progress("build-vlm-complete");
    if (!build_progress ||
        build_progress->stage != "complex_understanding" ||
        build_progress->phase_items_done != 1 ||
        build_progress->phase_items_total != 1 ||
        build_progress->qwen_required != 1 ||
        build_progress->qwen_completed != 1 ||
        build_progress->resource_state != "ready" ||
        !build_progress->waiting_reason.empty()) {
        std::cerr << "multimodal build progress was not persisted\n";
        return 2441;
    }
    const auto staged_work =
        multimodal.work_item("build-vlm-complete", 22);
    if (!staged_work || !staged_work->vlm_completed ||
        staged_work->vlm_json.empty() ||
        staged_work->completed_stage != "complex_understanding") {
        std::cerr << "multimodal VLM checkpoint was not persisted\n";
        return 244;
    }
    for (const auto* name_space : {"ocr", "visual", "context", "fused"}) {
        multimodal.stage({22, "hash-22", "build-vlm-complete", name_space,
                          {1.0F, 0.0F, 0.0F}});
    }
    multimodal.stage_fusion_complete("build-vlm-complete", 22);
    const auto fused_work =
        multimodal.work_item("build-vlm-complete", 22);
    if (!fused_work || fused_work->completed_stage != "semantic_fusion") {
        std::cerr << "multimodal fusion checkpoint was not persisted\n";
        return 2442;
    }
    if (!multimodal.publish("build-vlm-complete")) {
        std::cerr << "complete strict VLM build was not published\n";
        return 245;
    }
    multimodal.remove(1);
    if (multimodal.get(1, "fused")) {
        return 25;
    }

    multimodal.begin_build("build-empty", "pipeline-v2", "contract-empty", 0);
    if (!multimodal.publish("build-empty") ||
        multimodal.active_version() != "build-empty") {
        return 26;
    }
    multimodal.begin_build("build-incomplete", "pipeline-v2",
                           "contract-incomplete", 2);
    multimodal.stage({1, "hash-a", "build-incomplete", "visual",
                      {1.0F, 0.0F, 0.0F}});
    if (multimodal.publish("build-incomplete") ||
        multimodal.active_version() != "build-empty") {
        return 27;
    }

    multimodal.begin_build("build-cancelled", "pipeline-v2",
                           "contract-cancelled", 1);
    multimodal.stage({1, "hash-a", "build-cancelled", "visual",
                      {1.0F, 0.0F, 0.0F}});
    multimodal.cancel_build("build-cancelled");
    if (multimodal.publish("build-cancelled") ||
        multimodal.active_version() != "build-empty") {
        return 28;
    }

    multimodal.begin_build("build-orphaned", "pipeline-v2",
                           "contract-orphaned", 1, 4, "dead-owner");
    {
        ohmymeme::MultimodalIndexStore recovered(root / L"multimodal.db");
        if (recovered.build_status("build-orphaned") != "interrupted" ||
            recovered.build_failure_reason("build-orphaned") !=
                "previous_process_interrupted" ||
            recovered.latest_build_status() != "interrupted") {
            std::cerr << "orphaned multimodal build was not interrupted\n";
            return 281;
        }
    }

    if (ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "error", false, false, true}) ||
        ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "cancelled", false, false, true}) ||
        ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "interrupted", false, false, true}) ||
        ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "failed", false, false, true}) ||
        ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "ready", true, true, true}) ||
        ohmymeme::should_start_suggestion_index_build(
            {false, true, false, "ready", true, true, true}) ||
        !ohmymeme::should_start_suggestion_index_build(
            {true, false, true, "error", false, false, true}) ||
        !ohmymeme::should_start_suggestion_index_build(
            {false, true, true, "ready", true, true, true}) ||
        !ohmymeme::should_start_suggestion_index_build(
            {false, false, true, "not_ready", false, false, true})) {
        std::cerr << "suggestion index start policy is wrong\n";
        return 29;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
