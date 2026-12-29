#include "ohmymeme/bge_m3_runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <onnxruntime_cxx_api.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::filesystem::path temporary_directory(const char* name) {
    auto path = std::filesystem::temp_directory_path() /
                (std::string("ohmymeme-bge-m3-") + name);
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
    return path;
}

void write_tokenizer(const std::filesystem::path& path) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << R"({
  "version":"1.0",
  "added_tokens":[
    {"id":0,"content":"<s>","special":true},
    {"id":1,"content":"<pad>","special":true},
    {"id":2,"content":"</s>","special":true},
    {"id":3,"content":"<unk>","special":true},
    {"id":250001,"content":"<mask>","special":true}
  ],
  "pre_tokenizer":{"type":"Metaspace","replacement":"\u2581","prepend_scheme":"always","split":true},
  "model":{"type":"Unigram","unk_id":3,"vocab":[
    ["<s>",0.0],["<pad>",0.0],["</s>",0.0],["<unk>",0.0],
    ["\u2581",-0.1],["\u2581\u4f60",-0.2],["\u597d",-0.2],["\u4f60",-1.0]
  ]}
})";
}

void tokenizer_applies_xlmr_specials_and_metaspace() {
    const auto root = temporary_directory("tokenizer");
    const auto tokenizer_path = root / "tokenizer.json";
    write_tokenizer(tokenizer_path);

    ohmymeme::BgeM3Tokenizer tokenizer(tokenizer_path, 16);
    const auto tokens = tokenizer.encode("你好");
    require(tokens == std::vector<std::int64_t>({0, 5, 6, 2}),
            "XLM-R tokenizer must add BOS/EOS and apply leading metaspace");
    require(tokenizer.bos_id() == 0 && tokenizer.pad_id() == 1 &&
                tokenizer.eos_id() == 2 && tokenizer.unk_id() == 3 &&
                tokenizer.mask_id() == 250001,
            "BGE-M3 special token ids must match the published contract");

    const auto unknown = tokenizer.encode("你x");
    require(unknown.front() == 0 && unknown.back() == 2,
            "unknown input must retain sequence boundary tokens");
    require(std::find(unknown.begin(), unknown.end(), 3) != unknown.end(),
            "unknown input must fail closed to the UNK token");
    std::filesystem::remove_all(root);
}

void missing_model_fails_closed_without_becoming_resident() {
    const auto root = temporary_directory("missing");
    const auto tokenizer_path = root / "tokenizer.json";
    write_tokenizer(tokenizer_path);

    ohmymeme::BgeM3Runtime runtime(
        {root / "missing-model.onnx", tokenizer_path, 1024, 32});
    require(runtime.embed("test").empty(),
            "missing production model must return no embedding");
    require(!runtime.resident(),
            "failed model load must not report a resident inference session");
    require(runtime.execution_provider() == "unavailable",
            "missing model must expose an unavailable provider");
    std::filesystem::remove_all(root);
}

void runtime_is_lazy_and_can_release_then_reload() {
    const auto root = temporary_directory("lifecycle");
    const auto tokenizer_path = root / "tokenizer.json";
    write_tokenizer(tokenizer_path);
    int loads = 0;
    int releases = 0;
    ohmymeme::BgeM3RuntimeCallbacks callbacks;
    callbacks.load = [&] { ++loads; return true; };
    callbacks.infer = [](const std::vector<std::int64_t>& ids,
                         const std::vector<std::int64_t>&) {
        std::vector<float> result(1024, 0.0F);
        result[static_cast<std::size_t>(ids.at(1)) % result.size()] = 2.0F;
        result[17] += 1.0F;
        return result;
    };
    callbacks.release = [&] { ++releases; };
    callbacks.execution_provider = [] { return std::string("fixture"); };

    ohmymeme::BgeM3Runtime runtime(
        {root / "fixture.onnx", tokenizer_path, 1024, 32}, callbacks);
    require(!runtime.resident() && loads == 0,
            "BGE-M3 runtime must start unloaded");
    const auto first = runtime.embed("你好");
    require(runtime.resident() && loads == 1 && first.size() == 1024,
            "first embedding must lazily load the runtime");
    float norm = 0.0F;
    for (const auto value : first) {
        norm += value * value;
    }
    require(std::abs(std::sqrt(norm) - 1.0F) < 0.0001F,
            "embedding must be L2 normalized");
    runtime.release();
    require(!runtime.resident() && releases == 1,
            "release must unload the inference runtime");
    require(runtime.embed("你好").size() == 1024 && loads == 2,
            "embedding after release must reload the runtime");
    std::filesystem::remove_all(root);
}

void fusion_embeds_independent_semantic_documents() {
    const auto root = temporary_directory("fusion");
    const auto tokenizer_path = root / "tokenizer.json";
    write_tokenizer(tokenizer_path);
    ohmymeme::BgeM3RuntimeCallbacks callbacks;
    callbacks.load = [] { return true; };
    callbacks.infer = [](const std::vector<std::int64_t>& ids,
                         const std::vector<std::int64_t>&) {
        std::vector<float> result(1024, 0.0F);
        std::int64_t hash = 0;
        for (const auto id : ids) {
            hash = hash * 131 + id;
        }
        result[static_cast<std::size_t>(hash & 1023)] = 1.0F;
        return result;
    };
    callbacks.release = [] {};
    callbacks.execution_provider = [] { return std::string("fixture"); };
    ohmymeme::BgeM3Runtime runtime(
        {root / "fixture.onnx", tokenizer_path, 1024, 128}, callbacks);

    ohmymeme::OcrResult ocr;
    ocr.lines.push_back({"你礼貌吗", 0.96F, {0, 0, 20, 10}});
    ocr.confidence = 0.96F;
    ohmymeme::VisualUnderstanding visual;
    visual.labels = {"反问", "无语"};
    visual.description = "人物摊手并露出无语表情";
    visual.confidence = 0.88F;
    ohmymeme::SemanticDocument detailed;
    detailed.actions = {"摊手"};
    detailed.emotions = {"无语"};
    detailed.intents = {"反问"};
    detailed.network_meaning = "质疑对方是否有礼貌";
    detailed.contexts = {"对方说话冒犯时反问"};
    detailed.negative_contexts = {"正式道歉"};
    detailed.semantic_phrases = {"你礼貌吗", "会不会说话"};
    detailed.confidence = 0.91F;

    const auto fused = runtime.fuse(ocr, visual, detailed);
    require(fused.ocr_embedding.size() == 1024,
            "fusion must emit an OCR namespace vector");
    require(fused.document.context_embedding.size() == 1024 &&
                fused.document.fused_embedding.size() == 1024,
            "fusion must emit context and fused namespace vectors");
    require(fused.ocr_embedding != fused.document.context_embedding &&
                fused.document.context_embedding !=
                    fused.document.fused_embedding,
            "namespace vectors must come from independent semantic inputs");
    require(fused.document.ocr_text == "你礼貌吗" &&
                fused.document.visual_description == visual.description,
            "fusion must preserve OCR and visual evidence in the document");
    ocr.lines.clear();
    const auto no_text = runtime.fuse(ocr, visual, detailed);
    require(no_text.ocr_embedding.size() == 1024,
            "images without OCR text must retain an OCR namespace vector");
    std::filesystem::remove_all(root);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 &&
            std::string_view(argv[1]) == "--real-contract-probe") {
            const auto root = std::filesystem::path(
                std::u8string(reinterpret_cast<const char8_t*>(argv[2])));
            const auto model = root / L"model_int8.onnx";
            require(std::filesystem::is_regular_file(model),
                    "real BGE-M3 model asset is missing");
            Ort::Env environment(ORT_LOGGING_LEVEL_WARNING,
                                 "OhMyMemeBgeM3ContractProbe");
            Ort::SessionOptions options;
            options.SetGraphOptimizationLevel(
                GraphOptimizationLevel::ORT_DISABLE_ALL);
            Ort::Session session(environment, model.c_str(), options);
            Ort::AllocatorWithDefaultOptions allocator;
            require(session.GetInputCount() == 2 &&
                        session.GetOutputCount() >= 1,
                    "real BGE-M3 ONNX node count does not match the contract");
            const auto input_ids_name =
                session.GetInputNameAllocated(0, allocator);
            const auto attention_mask_name =
                session.GetInputNameAllocated(1, allocator);
            const auto output_name =
                session.GetOutputNameAllocated(0, allocator);
            const auto input_ids_info =
                session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo();
            const auto attention_mask_info =
                session.GetInputTypeInfo(1).GetTensorTypeAndShapeInfo();
            const auto output_info =
                session.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo();
            const auto input_ids_shape = input_ids_info.GetShape();
            const auto attention_mask_shape = attention_mask_info.GetShape();
            const auto output_shape = output_info.GetShape();
            require(std::string_view(input_ids_name.get()) == "input_ids" &&
                        std::string_view(attention_mask_name.get()) ==
                            "attention_mask" &&
                        std::string_view(output_name.get()) ==
                            "last_hidden_state",
                    "real BGE-M3 ONNX node names do not match the contract");
            require(input_ids_info.GetElementType() ==
                            ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 &&
                        attention_mask_info.GetElementType() ==
                            ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 &&
                        output_info.GetElementType() ==
                            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT &&
                        input_ids_shape.size() == 2 &&
                        input_ids_shape[0] < 0 && input_ids_shape[1] < 0 &&
                        attention_mask_shape.size() == 2 &&
                        attention_mask_shape[0] < 0 &&
                        attention_mask_shape[1] < 0 &&
                        output_shape.size() == 3 && output_shape[0] < 0 &&
                        output_shape[1] < 0 && output_shape[2] == 1024,
                    "real BGE-M3 ONNX tensor types or shapes do not match");
            std::cout << "BGE_M3_CONTRACT=PASS\n";
            return 0;
        }
        if (argc == 3 &&
            std::string_view(argv[1]) == "--real-runtime-probe") {
            const auto root = std::filesystem::path(
                std::u8string(reinterpret_cast<const char8_t*>(argv[2])));
            const auto model = root / L"model_int8.onnx";
            const auto tokenizer = root / L"tokenizer.json";
            require(std::filesystem::is_regular_file(model),
                    "real BGE-M3 model asset is missing");
            require(std::filesystem::is_regular_file(tokenizer),
                    "real BGE-M3 tokenizer asset is missing");

            const auto tokenizer_load_started = std::chrono::steady_clock::now();
            ohmymeme::BgeM3Tokenizer real_tokenizer(tokenizer, 512);
            const auto tokenizer_load_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                           tokenizer_load_started);
            const auto tokenizer_encode_started =
                std::chrono::steady_clock::now();
            const auto tokens = real_tokenizer.encode(
                "笑死我了，这也太离谱了吧");
            const auto tokenizer_encode_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                           tokenizer_encode_started);
            require(tokens.size() > 2 && tokens.front() == 0 &&
                        tokens.back() == 2,
                    "real tokenizer did not produce a bounded XLM-R sequence");
            require(tokenizer_encode_elapsed < std::chrono::milliseconds(50),
                    "real short-text tokenization exceeded 50ms");

            ohmymeme::BgeM3Runtime runtime(
                {model, tokenizer, 1024, 512});
            const auto first_started = std::chrono::steady_clock::now();
            const auto first = runtime.embed("笑死我了，这也太离谱了吧");
            const auto first_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                           first_started);
            require(runtime.resident(),
                    "real BGE-M3 runtime did not become resident");
            require(first.size() == 1024,
                    "real BGE-M3 output dimension is not 1024");
            double first_norm = 0.0;
            for (const auto value : first) {
                first_norm += static_cast<double>(value) * value;
            }
            require(std::abs(std::sqrt(first_norm) - 1.0) < 0.0001,
                    "real BGE-M3 embedding is not L2 normalized");
            const auto provider = runtime.execution_provider();
            require(provider == "cuda",
                    "real BGE-M3 did not create a CUDA session");
            std::cout << "BGE_M3_PROVIDER=" << provider
                      << " FIRST_MS=" << first_elapsed.count() << '\n';

            const auto warm_started = std::chrono::steady_clock::now();
            const auto warm = runtime.embed("我真的会谢，你说得都对");
            const auto warm_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                           warm_started);
            require(warm.size() == 1024,
                    "warm BGE-M3 inference did not return 1024 values");

            runtime.release();
            require(!runtime.resident(),
                    "real BGE-M3 release kept the session resident");
            const auto reload_started = std::chrono::steady_clock::now();
            const auto reloaded = runtime.embed("别急，让我先缓一缓");
            const auto reload_elapsed = std::chrono::duration_cast<
                std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                           reload_started);
            require(reloaded.size() == 1024 && runtime.resident(),
                    "real BGE-M3 runtime did not reload after release");
            runtime.release();

            std::cout << "BGE_M3_PROVIDER=" << provider << '\n'
                      << "BGE_M3_TOKEN_COUNT=" << tokens.size() << '\n'
                      << "BGE_M3_TOKENIZER_LOAD_MS="
                      << tokenizer_load_elapsed.count() << '\n'
                      << "BGE_M3_TOKENIZER_ENCODE_MS="
                      << tokenizer_encode_elapsed.count()
                      << '\n'
                      << "BGE_M3_FIRST_MS=" << first_elapsed.count() << '\n'
                      << "BGE_M3_WARM_MS=" << warm_elapsed.count() << '\n'
                      << "BGE_M3_RELOAD_MS=" << reload_elapsed.count() << '\n'
                      << "BGE_M3_DIMENSION=" << first.size() << '\n'
                      << "BGE_M3_NORM=" << std::sqrt(first_norm) << '\n';
            return 0;
        }
        tokenizer_applies_xlmr_specials_and_metaspace();
        missing_model_fails_closed_without_becoming_resident();
        runtime_is_lazy_and_can_release_then_reload();
        fusion_embeds_independent_semantic_documents();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
