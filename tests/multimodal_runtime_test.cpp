#include "ohmymeme/multimodal_runtime.h"

#include <chrono>
#include <cmath>
#include <iostream>

#include <onnxruntime_cxx_api.h>

int main(int argc, char **argv) {
  if (argc == 5 && std::string_view(argv[1]) == "--ocr-load-probe") {
    const auto started = std::chrono::steady_clock::now();
    ohmymeme::OcrRuntime runtime({argv[2], argv[3], argv[4]});
    std::cout << "OCR_PROVIDER=" << runtime.execution_provider() << " LOAD_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - started)
                     .count()
              << std::endl;
    return runtime.execution_provider() == "cuda" ? 0 : 20;
  }
  if (argc == 3 && std::string_view(argv[1]) == "--cuda-session-probe") {
    const auto started = std::chrono::steady_clock::now();
    Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "cuda-session-probe");
    Ort::SessionOptions options;
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    options.AppendExecutionProvider_CUDA(OrtCUDAProviderOptions{});
    Ort::Session session(environment, std::filesystem::path(argv[2]).c_str(),
                         options);
    std::cout << "CUDA_SESSION_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - started)
                     .count()
              << std::endl;
    return 0;
  }
  if (argc == 4 && std::string_view(argv[1]) == "--ocr-contract-probe") {
    Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "OhMyMemeOcrContractProbe");
    Ort::SessionOptions options;
    Ort::AllocatorWithDefaultOptions allocator;
    for (int argument = 2; argument < 4; ++argument) {
      Ort::Session session(
          environment, std::filesystem::path(argv[argument]).c_str(), options);
      std::cout << (argument == 2 ? "OCR_DET" : "OCR_REC") << '\n';
      for (std::size_t index = 0; index < session.GetInputCount(); ++index) {
        const auto name = session.GetInputNameAllocated(index, allocator);
        const auto shape = session.GetInputTypeInfo(index)
                               .GetTensorTypeAndShapeInfo()
                               .GetShape();
        std::cout << "INPUT " << name.get();
        for (const auto value : shape)
          std::cout << ' ' << value;
        std::cout << '\n';
      }
      for (std::size_t index = 0; index < session.GetOutputCount(); ++index) {
        const auto name = session.GetOutputNameAllocated(index, allocator);
        const auto shape = session.GetOutputTypeInfo(index)
                               .GetTensorTypeAndShapeInfo()
                               .GetShape();
        std::cout << "OUTPUT " << name.get();
        for (const auto value : shape)
          std::cout << ' ' << value;
        std::cout << '\n';
      }
    }
    return 0;
  }
    if (argc == 3 && std::string_view(argv[1]) == "--qwen-runtime-probe") {
      const auto first_started = std::chrono::steady_clock::now();
      ohmymeme::QwenVlRuntime runtime({argv[2]});
    const auto fixture =
        std::filesystem::path(TEST_FIXTURE_ROOT) / L"cache" / L"b.gif";
    const auto result = runtime.understand(
        fixture, {{{"收到", 0.91F, {0, 0, 20, 12}}}, 0.91F, {}},
        {{"摇头", "拒绝"}, "人物摇头并摆手", 0.48F, {}});
    std::cout << "QWEN_PROVIDER=" << runtime.execution_provider()
              << " FIRST_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - first_started)
                     .count()
              << std::endl;
    if (!runtime.models_resident() || runtime.execution_provider() != "cuda" ||
        result.actions.empty() || result.emotions.empty() ||
        result.intents.empty() || result.network_meaning.empty() ||
        result.contexts.empty() || result.semantic_phrases.empty() ||
        result.confidence < 0.0F || result.confidence > 1.0F) {
      return 15;
    }
    runtime.release();
    if (runtime.models_resident()) {
      return 16;
    }
    const auto reloaded = runtime.understand(
        fixture, {{{"收到", 0.91F, {0, 0, 20, 12}}}, 0.91F, {}},
        {{"摇头", "拒绝"}, "人物摇头并摆手", 0.48F, {}});
    if (!runtime.models_resident() || reloaded.contexts.empty()) {
      return 17;
    }
      runtime.release();
      return 0;
    }
  if (argc == 4 &&
      std::string_view(argv[1]) == "--qwen-runtime-probe-path") {
      try {
        const auto first_started = std::chrono::steady_clock::now();
        ohmymeme::QwenVlRuntime runtime({argv[2]});
        const auto result = runtime.understand(argv[3], {}, {});
        std::cout << "QWEN_PROVIDER=" << runtime.execution_provider()
                  << " FIRST_MS="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - first_started)
                         .count()
                  << " CONTEXTS=" << result.contexts.size() << std::endl;
        runtime.release();
        return result.contexts.empty() ? 18 : 0;
      } catch (const std::exception &exception) {
        std::cerr << "QWEN_ERROR=" << exception.what() << std::endl;
        return 19;
      }
    }
  if (argc == 4 &&
      std::string_view(argv[1]) == "--qwen-runtime-release-probe") {
    try {
      ohmymeme::QwenVlRuntime runtime({argv[2]});
      const auto first = runtime.understand(argv[3], {}, {});
      std::cout << "FIRST_INFERENCE_DONE CONTEXTS=" << first.contexts.size()
                << std::endl;
      std::cin.get();

      runtime.release();
      std::cout << "RELEASE_DONE RESIDENT=" << runtime.models_resident()
                << " PROVIDER=" << runtime.execution_provider() << std::endl;
      std::cin.get();

      const auto second = runtime.understand(argv[3], {}, {});
      std::cout << "SECOND_INFERENCE_DONE CONTEXTS=" << second.contexts.size()
                << " PROVIDER=" << runtime.execution_provider() << std::endl;
      runtime.release();
      return first.contexts.empty() || second.contexts.empty() ? 21 : 0;
    } catch (const std::exception &exception) {
      std::cerr << "QWEN_RELEASE_PROBE_ERROR=" << exception.what()
                << std::endl;
      return 22;
    }
  }
  if ((argc == 5 || argc == 6) &&
      std::string_view(argv[1]) == "--ocr-runtime-probe") {
    const auto load_started = std::chrono::steady_clock::now();
    ohmymeme::OcrRuntime runtime({argv[2], argv[3], argv[4]});
    const auto load_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - load_started)
                             .count();
    std::cout << "OCR_PROVIDER=" << runtime.execution_provider()
              << " LOAD_MS=" << load_ms << std::endl;
    if (runtime.execution_provider() != "cuda") {
      return 18;
    }
    const auto fixture = argc == 6 ? std::filesystem::path(argv[5])
                                   : std::filesystem::path(TEST_FIXTURE_ROOT) /
                                         L"cache" / L"b.gif";
    const auto infer_started = std::chrono::steady_clock::now();
    const auto result = runtime.recognize(fixture, {0});
    const auto diagnostics = runtime.provider_diagnostics();
    const auto detection_diagnostics = runtime.detection_provider_diagnostics();
    const auto recognition_diagnostics =
        runtime.recognition_provider_diagnostics();
    std::cout << "OCR_INFER_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - infer_started)
                     .count()
              << " OCR_LINES=" << result.lines.size()
              << " OCR_CONFIDENCE=" << result.confidence << std::endl;
    for (std::size_t index = 0; index < result.lines.size(); ++index) {
      std::cout << " OCR_LINE_" << index
                << "_CONFIDENCE=" << result.lines[index].confidence
                << " OCR_LINE_" << index
                << "_TEXT_BYTES=" << result.lines[index].text.size()
                << std::endl;
    }
    std::cout << " OCR_FINAL_PROVIDER=" << diagnostics.provider
              << " OCR_FALLBACKS=" << diagnostics.fallbacks.size() << std::endl;
    if (runtime.execution_provider().empty() || result.confidence < 0.0F ||
        result.confidence > 1.0F) {
      return 10;
    }
    if (argc == 6 && diagnostics.provider.find("cpu") == std::string::npos) {
      return 21;
    }
    if (argc == 6 &&
        (detection_diagnostics.provider.find("cpu") == std::string::npos ||
         recognition_diagnostics.provider != "cuda")) {
      return 22;
    }
    return 0;
  }
  if (argc == 5 && std::string_view(argv[1]) == "--visual-runtime-probe") {
    const auto load_started = std::chrono::steady_clock::now();
    ohmymeme::VisualRuntime runtime({argv[2], argv[3], argv[4], 1152});
    std::cout << "VISUAL_PROVIDER=" << runtime.execution_provider()
              << " LOAD_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - load_started)
                     .count()
              << std::endl;
    if (runtime.execution_provider() != "cuda") {
      return 19;
    }
    const auto fixture =
        std::filesystem::path(TEST_FIXTURE_ROOT) / L"cache" / L"b.gif";
    const auto frames = ohmymeme::select_meme_key_frames(fixture, 3);
    const auto result = runtime.understand(
        fixture,
        frames.indices.empty() ? std::vector<std::size_t>{0} : frames.indices);
    double norm = 0.0;
    for (const auto value : result.embedding) {
      norm += static_cast<double>(value) * value;
    }
    if (runtime.execution_provider().empty() ||
        result.embedding.size() != 1152 || std::abs(norm - 1.0) > 0.001 ||
        result.confidence < 0.0F || result.confidence > 1.0F) {
      return 11;
    }
    runtime.force_cpu();
    const auto cpu_result = runtime.understand(
        fixture,
        frames.indices.empty() ? std::vector<std::size_t>{0} : frames.indices);
    if (runtime.execution_provider() != "cpu" ||
        cpu_result.embedding.size() != 1152) {
      return 23;
    }
    return 0;
  }
  if (argc == 6 &&
      std::string_view(argv[1]) == "--visual-runtime-probe-path") {
    const auto load_started = std::chrono::steady_clock::now();
    ohmymeme::VisualRuntime runtime({argv[2], argv[3], argv[4], 1152});
    const auto frames = ohmymeme::select_meme_key_frames(argv[5], 5);
    const auto result = runtime.understand(
        argv[5], frames.indices.empty() ? std::vector<std::size_t>{0}
                                        : frames.indices);
    double norm = 0.0;
    for (const auto value : result.embedding) {
      norm += static_cast<double>(value) * value;
    }
    std::cout << "VISUAL_PATH_PROVIDER=" << runtime.execution_provider()
              << " LOAD_MS="
              << std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - load_started)
                     .count()
              << " FRAMES=" << frames.indices.size()
              << " NORM=" << norm << " CONFIDENCE=" << result.confidence
              << " LABELS=" << result.labels.size()
              << " DESCRIPTION=" << result.description << std::endl;
    if (result.embedding.size() != 1152 || std::abs(norm - 1.0) > 0.001 ||
        result.confidence < 0.0F || result.confidence > 1.0F) {
      return 11;
    }
    return 0;
  }
  if (argc == 6 &&
      std::string_view(argv[1]) == "--visual-runtime-scan") {
    ohmymeme::VisualRuntime runtime({argv[2], argv[3], argv[4], 1152});
    std::size_t total = 0;
    std::size_t success = 0;
    for (const auto &entry : std::filesystem::directory_iterator(argv[5])) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const auto extension = entry.path().extension().wstring();
      if (extension != L".jpg" && extension != L".jpeg" &&
          extension != L".png" && extension != L".gif" &&
          extension != L".webp" && extension != L".bmp") {
        continue;
      }
      ++total;
      try {
        const auto frames = ohmymeme::select_meme_key_frames(entry.path(), 5);
        const auto result = runtime.understand(
            entry.path(), frames.indices.empty()
                              ? std::vector<std::size_t>{0}
                              : frames.indices);
        double norm = 0.0;
        for (const auto value : result.embedding) {
          norm += static_cast<double>(value) * value;
        }
        if (result.embedding.size() != 1152 ||
            std::abs(norm - 1.0) > 0.001) {
          std::cout << "INVALID " << entry.path().string() << std::endl;
          return 12;
        }
        ++success;
      } catch (const std::exception &exception) {
        std::cout << "FAIL " << entry.path().string() << " :: "
                  << exception.what() << " :: provider="
                  << runtime.execution_provider() << std::endl;
        return 13;
      }
      if (total % 25 == 0) {
        std::cout << "PROGRESS " << total << " success=" << success
                  << " provider=" << runtime.execution_provider() << std::endl;
      }
    }
    std::cout << "SCAN total=" << total << " success=" << success
              << " provider=" << runtime.execution_provider() << std::endl;
    return total == success ? 0 : 14;
  }
  ohmymeme::OcrDetectionMap map;
  map.width = 8;
  map.height = 6;
  map.probabilities.assign(map.width * map.height, 0.0F);
  for (std::size_t y = 1; y <= 2; ++y) {
    for (std::size_t x = 1; x <= 3; ++x) {
      map.probabilities[y * map.width + x] = 0.9F;
    }
  }
  for (std::size_t y = 3; y <= 4; ++y) {
    for (std::size_t x = 5; x <= 6; ++x) {
      map.probabilities[y * map.width + x] = 0.8F;
    }
  }
  const auto regions = ohmymeme::extract_ocr_regions(map, 80, 60);
  if (regions.size() != 2 || regions[0].left > 10 || regions[0].right < 40 ||
      regions[1].left > 50 || regions[1].bottom < 50) {
    std::cerr << "DB text region extraction failed\n";
    return 1;
  }

  const std::vector<std::string> dictionary{"", "笑", "死", "哈"};
  std::vector<float> logits(5 * dictionary.size(), -10.0F);
  const std::size_t winners[]{1, 1, 0, 2, 2};
  for (std::size_t step = 0; step < 5; ++step) {
    logits[step * dictionary.size() + winners[step]] = 10.0F;
  }
  const auto decoded = ohmymeme::decode_ocr_ctc(logits, 5, dictionary.size(),
                                                dictionary, {1, 2, 30, 20});
  if (decoded.text != "笑死" || decoded.confidence < 0.99F ||
      decoded.region.left != 1 || decoded.region.bottom != 20) {
    std::cerr << "PP-OCR CTC decoding failed\n";
    return 2;
  }

  const auto invalid = ohmymeme::decode_ocr_ctc({1.0F}, 2, 2, dictionary, {});
  if (!invalid.text.empty() || invalid.confidence != 0.0F) {
    std::cerr << "invalid CTC tensor was accepted\n";
    return 3;
  }

  const std::vector<std::string> dictionary_without_space{"", "泪", "目"};
  std::vector<float> logits_with_space(5 * 4, -10.0F);
  const std::size_t winners_with_space[]{1, 3, 3, 2, 0};
  for (std::size_t step = 0; step < 5; ++step) {
    logits_with_space[step * 4 + winners_with_space[step]] = 10.0F;
  }
  const auto decoded_with_space = ohmymeme::decode_ocr_ctc(
      logits_with_space, 5, 4, dictionary_without_space, {1, 2, 30, 20});
  if (decoded_with_space.text != "泪 目" ||
      decoded_with_space.confidence < 0.99F) {
    std::cerr << "PP-OCR implicit space class decoding failed\n";
    return 24;
  }

  const std::vector<float> normalized_probabilities{
      0.05F, 0.90F, 0.03F, 0.02F,
      0.80F, 0.10F, 0.05F, 0.05F,
      0.04F, 0.03F, 0.91F, 0.02F};
  const auto decoded_probabilities = ohmymeme::decode_ocr_ctc(
      normalized_probabilities, 3, 4, dictionary_without_space,
      {1, 2, 30, 20});
  if (decoded_probabilities.text != "泪目" ||
      decoded_probabilities.confidence < 0.90F) {
    std::cerr << "PP-OCR normalized probability confidence was softened twice\n";
    return 25;
  }

  const std::vector<ohmymeme::VisualLabelVector> labels{
      {"emotion", "开心", {1.0F, 0.0F, 0.0F}},
      {"emotion", "难过", {-1.0F, 0.0F, 0.0F}},
      {"action", "大笑", {0.8F, 0.6F, 0.0F}},
      {"action", "摇头", {0.0F, -1.0F, 0.0F}},
      {"context", "看到离谱内容时回复", {0.7F, 0.7F, 0.0F}}};
  const auto ranked =
      ohmymeme::rank_visual_labels({1.0F, 0.0F, 0.0F}, labels, 0.5F, 1);
  if (ranked.size() != 3 || ranked[0].first != "开心" ||
      ranked[1].first != "大笑" || ranked[2].first != "看到离谱内容时回复" ||
      ranked[0].second < ranked[1].second) {
    std::cerr << "SigLIP category label ranking failed\n";
    return 4;
  }
  if (!ohmymeme::rank_visual_labels({0.0F, 0.0F, 1.0F}, labels, 0.5F, 1)
           .empty()) {
    std::cerr << "low confidence visual labels were forced\n";
    return 5;
  }

  const std::vector<ohmymeme::VisualLabelVector> calibrated_labels{
      {"emotion", "委屈想哭", {0.15F, 0.988686F}}};
  const auto calibrated = ohmymeme::rank_visual_labels(
      {1.0F, 0.0F}, calibrated_labels, 0.5F, 1);
  if (calibrated.size() != 1 || calibrated[0].second < 0.60F ||
      calibrated[0].second > 0.70F) {
    std::cerr << "SigLIP calibrated confidence was not applied\n";
    return 26;
  }

  const auto semantic = ohmymeme::parse_vlm_semantic_document(R"json(
```json
{
  "actions": ["捂脸", "捂脸"],
  "emotions": ["无语"],
  "intents": ["吐槽"],
  "network_meaning": "对离谱发言表示无语",
  "contexts": ["这也太离谱了", "看到夸张说法时吐槽"],
  "negative_contexts": ["认真道歉"],
  "semantic_phrases": ["我服了", "真有你的"],
  "confidence": 0.86
}
```
)json");
  if (!semantic || semantic->actions != std::vector<std::string>{"捂脸"} ||
      semantic->emotions != std::vector<std::string>{"无语"} ||
      semantic->intents != std::vector<std::string>{"吐槽"} ||
      semantic->network_meaning != "对离谱发言表示无语" ||
      semantic->contexts.size() != 2 ||
      semantic->negative_contexts != std::vector<std::string>{"认真道歉"} ||
      semantic->semantic_phrases.size() != 2 ||
      std::abs(semantic->confidence - 0.86F) > 0.001F) {
    std::cerr << "valid VLM semantic JSON was not parsed\n";
    return 6;
  }
  if (ohmymeme::parse_vlm_semantic_document(
          R"({"actions":["摇头"],"emotions":["无语"],"intents":["吐槽"],"contexts":["看到离谱内容"],"negative_contexts":["安慰"],"semantic_phrases":["离谱"],"confidence":0.8})")) {
    std::cerr << "VLM JSON missing network meaning was accepted\n";
    return 7;
  }
  if (ohmymeme::parse_vlm_semantic_document(
          R"({"actions":["未知"],"emotions":["其他"],"intents":["占位"],"network_meaning":"不知道","contexts":["N/A"],"negative_contexts":["无"],"semantic_phrases":["待定"],"confidence":0.9})")) {
    std::cerr << "placeholder VLM JSON was accepted\n";
    return 8;
  }
  if (ohmymeme::parse_vlm_semantic_document(
          R"({"actions":["摇头"],"emotions":["无语"],"intents":["吐槽"],"network_meaning":"表示无语","contexts":[],"negative_contexts":["安慰"],"semantic_phrases":["离谱"],"confidence":1.2})")) {
    std::cerr << "invalid VLM confidence or empty contexts was accepted\n";
    return 9;
  }
  const auto missing_negative_contexts = ohmymeme::parse_vlm_semantic_document(
      R"({"actions":["摇头"],"emotions":["无语"],"intents":["吐槽"],"network_meaning":"表示无语","contexts":["看到离谱内容"],"semantic_phrases":["离谱"],"confidence":0.8})");
  if (!missing_negative_contexts ||
      !missing_negative_contexts->negative_contexts.empty()) {
    std::cerr << "missing negative contexts were rejected\n";
    return 10;
  }
  const auto placeholder_negative_contexts = ohmymeme::parse_vlm_semantic_document(
      R"({"actions":["摇头"],"emotions":["无语"],"intents":["吐槽"],"network_meaning":"表示无语","contexts":["看到离谱内容"],"negative_contexts":["无"],"semantic_phrases":["离谱"],"confidence":0.8})");
  if (!placeholder_negative_contexts ||
      !placeholder_negative_contexts->negative_contexts.empty()) {
    std::cerr << "placeholder negative contexts were rejected\n";
    return 11;
  }
  const auto scalar_semantic_fields = ohmymeme::parse_vlm_semantic_document(
      R"({"actions":"摇头","emotions":"无语","intents":"吐槽","network_meaning":"表示无语","contexts":"看到离谱内容","semantic_phrases":"离谱","confidence":"0.8"})");
  if (!scalar_semantic_fields ||
      scalar_semantic_fields->actions != std::vector<std::string>{"摇头"} ||
      scalar_semantic_fields->contexts !=
          std::vector<std::string>{"看到离谱内容"} ||
      std::abs(scalar_semantic_fields->confidence - 0.8F) > 0.001F) {
    std::cerr << "scalar VLM semantic fields were rejected\n";
    return 27;
  }
  const auto empty_actions = ohmymeme::parse_vlm_semantic_document(
      R"({"actions":[],"emotions":["呆滞"],"intents":["表达无语"],"network_meaning":"表示对某事感到无语或懵圈","contexts":["聊天中对方说奇怪话"],"negative_contexts":[],"semantic_phrases":["无语"],"confidence":0.8})");
  if (!empty_actions || !empty_actions->actions.empty()) {
    std::cerr << "empty VLM actions were rejected\n";
    return 43;
  }
  const auto empty_intents = ohmymeme::parse_vlm_semantic_document(
      R"({"actions":[],"emotions":["呆萌"],"intents":[],"network_meaning":"二次元少女风格表情包","contexts":["发呆表情包"],"negative_contexts":[],"semantic_phrases":["粉色系动漫少女"],"confidence":0.8})");
  if (!empty_intents || !empty_intents->intents.empty()) {
    std::cerr << "empty VLM intents were rejected\n";
    return 45;
  }
  if (ohmymeme::parse_vlm_semantic_document(
          R"({"actions":[],"emotions":[],"intents":[],"network_meaning":"图片含义","contexts":["聊天"],"negative_contexts":[],"semantic_phrases":["表情包"],"confidence":0.5})")) {
    std::cerr << "VLM document without action, emotion, or intent was accepted\n";
    return 46;
  }
  const auto array_network_meaning =
      ohmymeme::parse_vlm_semantic_document(
          R"({"actions":["阅读"],"emotions":["专注"],"intents":["获取信息"],"network_meaning":["认真阅读新闻","信息接收者"],"contexts":["学习场景"],"negative_contexts":[],"semantic_phrases":["认真看新闻"],"confidence":0.8})");
  if (!array_network_meaning ||
      array_network_meaning->network_meaning !=
          "认真阅读新闻、信息接收者") {
    std::cerr << "array VLM network meaning was rejected\n";
    return 44;
  }

  ohmymeme::QwenVlRuntime qwen({L"missing-qwen-model"});
  if (qwen.models_resident()) {
    std::cerr << "Qwen model loaded before first complex sample\n";
    return 12;
  }
  try {
    static_cast<void>(qwen.understand(std::filesystem::path(TEST_FIXTURE_ROOT) /
                                          L"cache" / L"b.gif",
                                      {}, {}));
    std::cerr << "missing Qwen model contract was accepted\n";
    return 13;
  } catch (const std::exception &) {
  }
  qwen.release();
  if (qwen.models_resident()) {
    std::cerr << "Qwen model remained resident after release\n";
    return 14;
  }
  const auto short_limits = ohmymeme::qwen_generation_limits(128);
  const auto production_limits = ohmymeme::qwen_generation_limits(2113);
  const auto near_cap_limits = ohmymeme::qwen_generation_limits(4000);
  const auto large_image_limits = ohmymeme::qwen_generation_limits(8805);
  const auto capped_limits = ohmymeme::qwen_generation_limits(16384);
  const auto injected_limits = ohmymeme::qwen_generation_limits(
      100, {.sequence_cap = 512, .new_token_budget = 32});
  if (short_limits.max_length != 384 || short_limits.hard_abort_length != 384 ||
      production_limits.max_length != 2369 ||
      production_limits.hard_abort_length != 2369 ||
      near_cap_limits.max_length != 4256 ||
      near_cap_limits.hard_abort_length != 4256 ||
      large_image_limits.max_length != 9061 ||
      large_image_limits.hard_abort_length != 9061 ||
      capped_limits.max_length != 16384 ||
      capped_limits.hard_abort_length != 16384 ||
      injected_limits.max_length != 132 ||
      injected_limits.hard_abort_length != 132 ||
      ohmymeme::qwen_generation_max_length(2113) != 2369 ||
      ohmymeme::qwen_generation_max_length(4000) != 4256 ||
      ohmymeme::qwen_generation_max_length(8805) != 9061 ||
      ohmymeme::qwen_generation_max_length(16384) != 16384 ||
      !ohmymeme::qwen_prompt_has_generation_room(2113) ||
      !ohmymeme::qwen_prompt_has_generation_room(8805) ||
      ohmymeme::qwen_prompt_has_generation_room(16384)) {
    std::cerr << "Qwen generation budget is wrong\n";
    return 23;
  }
  if (ohmymeme::classify_vlm_runtime_error(
          "input_ids size (2113) + current sequence length (0) exceeds "
          "max length (1024)") != "vlm_input_too_long" ||
      ohmymeme::classify_vlm_runtime_error(
          "BFCArena::AllocateRawInternal Failed to allocate memory for "
          "requested buffer of size 2305172992") != "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error(
          "Non-zero status code returned while running Mul node. "
          "Name:'/model/layers.0/mlp/Mul' Status Message: bad allocation") !=
          "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error(
          "onnxruntime::BFCArena::AllocateRawInternal Available memory of "
          "111149056 is smaller than requested bytes of 171310080") !=
          "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error(
          "CUDA allocator failed to allocate temporary buffer") !=
          "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error("CUDA failure 2: out of memory") !=
          "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error("CUDNN_STATUS_ALLOC_FAILED") !=
          "vlm_resource_exhausted" ||
      ohmymeme::classify_vlm_runtime_error("vlm_output_invalid") !=
          "vlm_output_invalid" ||
      !ohmymeme::is_optional_vlm_failure("vlm_input_too_long") ||
      !ohmymeme::is_optional_vlm_failure("vlm_resource_exhausted") ||
      !ohmymeme::is_optional_vlm_failure(
          "input_ids size (2113) + current sequence length (0) exceeds "
          "max length (1024)")) {
    std::cerr << "VLM length errors were not classified as optional\n";
    return 24;
  }
  if (!ohmymeme::is_visual_cuda_runtime_failure(
          "status code returned while running Conv node. "
          "Failed to initialize CUDNN Frontend: CUDNN_FE failure 8: "
          "HEURISTIC") ||
      ohmymeme::is_visual_cuda_runtime_failure("visual_output_invalid")) {
    std::cerr << "visual CUDA runtime failure classification is wrong\n";
    return 25;
  }
  const auto qwen_cuda_options =
      ohmymeme::qwen_cuda_provider_options(8ULL * 1024ULL * 1024ULL * 1024ULL);
  if (qwen_cuda_options.arena_extend_strategy != "1" ||
      qwen_cuda_options.gpu_mem_limit != "8589934592" ||
      qwen_cuda_options.cudnn_conv_use_max_workspace != "0") {
    std::cerr << "Qwen GenAI CUDA provider options are not numeric\n";
    return 26;
  }
  return 0;
}
