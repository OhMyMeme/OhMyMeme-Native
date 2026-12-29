#include "ohmymeme/embedding_index.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--onnx-contract-probe") {
        Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "contract-probe");
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_DISABLE_ALL);
        const auto model = std::filesystem::path(
            std::u8string(reinterpret_cast<const char8_t*>(argv[2])));
        Ort::Session session(environment, model.c_str(), options);
        Ort::AllocatorWithDefaultOptions allocator;
        auto print_node = [&](bool input, std::size_t index) {
            auto name = input ? session.GetInputNameAllocated(index, allocator)
                              : session.GetOutputNameAllocated(index, allocator);
            auto info = input ? session.GetInputTypeInfo(index)
                              : session.GetOutputTypeInfo(index);
            const auto tensor = info.GetTensorTypeAndShapeInfo();
            std::cout << (input ? "INPUT " : "OUTPUT ") << name.get()
                      << " type=" << tensor.GetElementType() << " shape=";
            for (const auto dimension : tensor.GetShape()) {
                std::cout << dimension << ',';
            }
            std::cout << '\n';
        };
        for (std::size_t index = 0; index < session.GetInputCount(); ++index) {
            print_node(true, index);
        }
        for (std::size_t index = 0; index < session.GetOutputCount(); ++index) {
            print_node(false, index);
        }
        return 0;
    }
    const auto runtime = ohmymeme::available_execution_providers();
    const auto runtime_cpu = std::find(runtime.begin(), runtime.end(),
                                       "CPUExecutionProvider");
    if (runtime_cpu == runtime.end()) {
        std::cerr << "loaded ORT runtime does not expose CPU provider\n";
        return 1;
    }
    const bool fallback_probe =
        argc == 3 && std::string_view(argv[1]) == "--bge-fallback-probe";
    if (!fallback_probe &&
        std::find(runtime.begin(), runtime.end(), "CUDAExecutionProvider") ==
            runtime.end()) {
        std::cerr << "loaded ORT GPU runtime does not expose CUDA provider\n";
        return 15;
    }
    const auto runtime_preferred =
        ohmymeme::preferred_execution_providers(runtime);
    if (runtime_preferred.empty() || runtime_preferred.back() != "cpu") {
        std::cerr << "loaded ORT runtime has no CPU fallback\n";
        return 2;
    }

    const auto cpu_only = ohmymeme::preferred_execution_providers(
        {"CPUExecutionProvider"});
    if (cpu_only != std::vector<std::string>{"cpu"}) {
        std::cerr << "cpu-only provider fallback is incorrect\n";
        return 3;
    }

    const auto directml = ohmymeme::preferred_execution_providers(
        {"CPUExecutionProvider", "DmlExecutionProvider"});
    if (directml != std::vector<std::string>{"directml", "cpu"}) {
        std::cerr << "directml provider preference is incorrect\n";
        return 4;
    }

    const auto cuda = ohmymeme::preferred_execution_providers(
        {"CPUExecutionProvider", "DmlExecutionProvider",
         "CUDAExecutionProvider"});
    if (cuda != std::vector<std::string>{"cuda", "directml", "cpu"}) {
        std::cerr << "cuda provider preference is incorrect\n";
        return 5;
    }

    const auto contract = ohmymeme::default_runtime_text_model_contract();
    if (contract.model_id != "Xenova/bge-small-zh-v1.5" ||
        contract.revision != "75c43b069aac4d136ba6bc1122f995fedcfd2781" ||
        contract.model_filename != L"model_int8.onnx" ||
        contract.vocab_filename != L"vocab.txt" ||
        contract.model_size != 23903394 || contract.vocab_size != 109540 ||
        contract.model_sha256 !=
            "b9837c19ce154ff0726d398ee77abbc03a7faf0476c6f93016c84e531be7ebb5" ||
        contract.vocab_sha256 !=
            "45bbac6b341c319adc98a532532882e91a9cefc0329aa57bac9ae761c27b291c" ||
        contract.dimension != 512 || contract.maximum_tokens != 512 ||
        contract.inputs != std::vector<std::string>{
                               "input_ids", "attention_mask",
                               "token_type_ids"} ||
        contract.outputs != std::vector<std::string>{"last_hidden_state"}) {
        std::cerr << "runtime text model contract is not pinned\n";
        return 6;
    }

    if (argc == 3 &&
        (std::string_view(argv[1]) == "--bge-runtime-probe" ||
         fallback_probe)) {
        const auto directory = std::filesystem::path(argv[2]);
        const auto provisioned =
            std::filesystem::temp_directory_path() /
            L"OhMyMemeNativeBgeProvisionTest";
        std::error_code cleanup_error;
        std::filesystem::remove_all(provisioned, cleanup_error);
        if (!ohmymeme::provision_runtime_text_model_assets(
                directory, provisioned, contract)) {
            std::cerr << "runtime text assets were not provisioned\n";
            return 12;
        }
        if (ohmymeme::validate_runtime_text_model_assets(provisioned, contract) !=
            ohmymeme::EmbeddingModelStatus::ready) {
            std::cerr << "provisioned runtime text assets were not validated\n";
            return 13;
        }
        {
            std::ofstream corrupt(provisioned / contract.model_filename,
                                  std::ios::binary | std::ios::trunc);
            corrupt << "corrupt";
        }
        if (ohmymeme::validate_runtime_text_model_assets(provisioned, contract) !=
                ohmymeme::EmbeddingModelStatus::hash_error ||
            !ohmymeme::provision_runtime_text_model_assets(
                directory, provisioned, contract) ||
            ohmymeme::validate_runtime_text_model_assets(provisioned, contract) !=
                ohmymeme::EmbeddingModelStatus::ready ||
            std::filesystem::exists(provisioned /
                                    (contract.model_filename.wstring() +
                                     L".part"))) {
            std::cerr << "runtime text asset repair was not atomic\n";
            return 14;
        }
        auto callbacks = ohmymeme::create_onnxruntime_text_embedding_callbacks(
            provisioned, contract);
        const auto first = callbacks.embed_text(L"笑死我了");
        if (first.size() != 512 || !callbacks.runtime_resident()) {
            std::cerr << "runtime text embedding output is invalid\n";
            return 7;
        }
        double norm = 0.0;
        for (const auto value : first) {
            norm += static_cast<double>(value) * value;
        }
        if (std::abs(std::sqrt(norm) - 1.0) > 0.0001) {
            std::cerr << "runtime text embedding is not L2 normalized\n";
            return 8;
        }
        const auto provider = callbacks.execution_provider();
        const auto diagnostics = callbacks.provider_diagnostics();
        if (!fallback_probe && provider != "cuda") {
            std::cerr << "runtime text model did not create a CUDA session: "
                      << provider << '\n';
            return 9;
        }
        if (fallback_probe &&
            (provider != "cpu" || diagnostics.fallbacks.empty() ||
             diagnostics.error.empty())) {
            std::cerr << "runtime text CUDA failure did not fall back with "
                         "diagnostics: "
                      << provider << '\n';
            return 16;
        }
        callbacks.release_runtime();
        if (callbacks.runtime_resident()) {
            std::cerr << "runtime text session was not released\n";
            return 10;
        }
        if (callbacks.execution_provider() != provider ||
            callbacks.runtime_resident()) {
            std::cerr << "provider status query reloaded the runtime\n";
            return 101;
        }
        const auto second = callbacks.embed_text(L"这也太离谱了吧");
        if (second.size() != 512 || !callbacks.runtime_resident()) {
            std::cerr << "runtime text session did not reload\n";
            return 11;
        }
        callbacks.release_runtime();
        std::filesystem::remove_all(provisioned, cleanup_error);
    }

    return 0;
}
