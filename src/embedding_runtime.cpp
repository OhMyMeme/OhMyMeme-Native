#include "ohmymeme/embedding_index.h"
#include "ohmymeme/suggestion_build_scheduler.h"

#include <onnxruntime_cxx_api.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t kTextLength = 64;
constexpr std::size_t kImageSize = 224;

Ort::Env& runtime_environment() {
    static Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "OhMyMemeNative");
    return environment;
}

void append_cuda_provider(Ort::SessionOptions& options) {
    Ort::CUDAProviderOptions cuda_options;
    cuda_options.Update({{"arena_extend_strategy", "kSameAsRequested"},
                         {"cudnn_conv_algo_search", "DEFAULT"}});
    const auto gpu_limit = suggestion_cuda_gpu_mem_limit(
        sample_suggestion_resource_snapshot());
    if (gpu_limit != 0) {
        cuda_options.Update({{"gpu_mem_limit", std::to_string(gpu_limit)}});
    }
    options.AppendExecutionProvider_CUDA_V2(*cuda_options);
}

std::wstring widen_utf8(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          value.data(),
                                          static_cast<int>(value.size()),
                                          nullptr, 0);
    if (size <= 0) {
        throw std::runtime_error("vocab_utf8_invalid");
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), size);
    return result;
}

bool chinese(wchar_t value) {
    return (value >= 0x3400 && value <= 0x4DBF) ||
           (value >= 0x4E00 && value <= 0x9FFF) ||
           (value >= 0xF900 && value <= 0xFAFF);
}

bool punctuation(wchar_t value) {
    return (value < 128 && std::ispunct(static_cast<unsigned char>(value))) ||
           (value >= 0x3000 && value <= 0x303F) ||
           (value >= 0xFF00 && value <= 0xFF65);
}

bool has_provider(const std::vector<std::string>& available,
                  std::string_view name) {
    return std::find(available.begin(), available.end(), name) !=
           available.end();
}

bool append_directml_provider(Ort::SessionOptions& options) {
    using AppendDirectml = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, int);
    const auto runtime = GetModuleHandleW(L"onnxruntime.dll");
    const auto append = runtime
                            ? reinterpret_cast<AppendDirectml>(GetProcAddress(
                                  runtime,
                                  "OrtSessionOptionsAppendExecutionProvider_DML"))
                            : nullptr;
    if (!append) {
        return false;
    }
    auto* status = append(static_cast<OrtSessionOptions*>(options), 0);
    if (!status) {
        return true;
    }
    Ort::GetApi().ReleaseStatus(status);
    return false;
}

class ChineseClipRuntime {
public:
    ChineseClipRuntime(std::filesystem::path model,
                       std::filesystem::path vocab,
                       std::size_t dimension)
        : dimension_(dimension), session_(nullptr) {
        load_vocab(vocab);
        const auto inference_threads = suggestion_cpu_intra_op_threads();
        const auto available = Ort::GetAvailableProviders();
        auto make_options = [&] {
            Ort::SessionOptions options;
            options.SetIntraOpNumThreads(inference_threads);
            options.SetInterOpNumThreads(suggestion_cpu_inter_op_threads());
            options.SetGraphOptimizationLevel(
                GraphOptimizationLevel::ORT_ENABLE_ALL);
            return options;
        };
        auto try_provider = [&](std::string_view provider) {
            try {
                auto options = make_options();
                if (provider == "cuda") {
                    if (!has_provider(available, "CUDAExecutionProvider")) {
                        return false;
                    }
                    append_cuda_provider(options);
                } else if (provider == "directml") {
                    if (!has_provider(available, "DmlExecutionProvider") ||
                        !append_directml_provider(options)) {
                        return false;
                    }
                }
                session_ = Ort::Session(runtime_environment(), model.c_str(),
                                        options);
                provider_ = std::string(provider);
                return true;
            } catch (...) {
                return false;
            }
        };
        if (!try_provider("cuda") && !try_provider("directml")) {
            session_ = Ort::Session(runtime_environment(), model.c_str(),
                                    make_options());
            provider_ = "cpu";
        }
    }

    std::size_t probe() {
        const auto result = evaluate({101, 102}, zero_image());
        if (result.first.size() != dimension_ ||
            result.second.size() != dimension_) {
            throw std::runtime_error("model_output_dimension_mismatch");
        }
        return result.first.size();
    }

    std::vector<float> image(const std::filesystem::path& path) {
        return evaluate({101, 102}, load_image(path)).second;
    }

    std::vector<float> text(const std::wstring& value) {
        return evaluate(tokenize(value), zero_image()).first;
    }

    [[nodiscard]] const std::string& provider() const { return provider_; }

private:
    void load_vocab(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        std::string line;
        std::int64_t index = 0;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            vocab_.emplace(widen_utf8(line), index++);
        }
        if (vocab_.size() < 21128 || !vocab_.contains(L"[CLS]") ||
            !vocab_.contains(L"[SEP]") || !vocab_.contains(L"[UNK]")) {
            throw std::runtime_error("vocab_invalid");
        }
    }

    std::vector<std::wstring> basic_tokens(std::wstring value) const {
        std::vector<std::wstring> tokens;
        std::wstring current;
        auto flush = [&] {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
        };
        for (auto ch : value) {
            if (ch >= L'A' && ch <= L'Z') {
                ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
            }
            if (std::iswspace(ch)) {
                flush();
            } else if (chinese(ch) || punctuation(ch)) {
                flush();
                tokens.emplace_back(1, ch);
            } else {
                current.push_back(ch);
            }
        }
        flush();
        return tokens;
    }

    std::vector<std::int64_t> tokenize(const std::wstring& value) const {
        std::vector<std::int64_t> result{101};
        for (const auto& token : basic_tokens(value)) {
            if (result.size() + 1 >= kTextLength) {
                break;
            }
            if (const auto found = vocab_.find(token); found != vocab_.end()) {
                result.push_back(found->second);
                continue;
            }
            std::size_t start = 0;
            std::vector<std::int64_t> pieces;
            bool failed = false;
            while (start < token.size()) {
                std::size_t end = token.size();
                auto piece = vocab_.end();
                while (end > start) {
                    auto candidate = token.substr(start, end - start);
                    if (start != 0) {
                        candidate.insert(0, L"##");
                    }
                    piece = vocab_.find(candidate);
                    if (piece != vocab_.end()) {
                        break;
                    }
                    --end;
                }
                if (piece == vocab_.end()) {
                    failed = true;
                    break;
                }
                pieces.push_back(piece->second);
                start = end;
            }
            if (failed) {
                result.push_back(100);
            } else {
                for (const auto piece : pieces) {
                    if (result.size() + 1 >= kTextLength) {
                        break;
                    }
                    result.push_back(piece);
                }
            }
        }
        result.push_back(102);
        return result;
    }

    static std::vector<float> zero_image() {
        return std::vector<float>(3 * kImageSize * kImageSize, 0.0F);
    }

    static std::vector<float> load_image(const std::filesystem::path& path) {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), kImageSize, kImageSize,
                                      WICBitmapInterpolationModeFant)) ||
            FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(
                scaler.Get(), GUID_WICPixelFormat24bppRGB,
                WICBitmapDitherTypeNone, nullptr, 0.0,
                WICBitmapPaletteTypeCustom))) {
            throw std::runtime_error("image_decode_failed");
        }
        std::vector<unsigned char> rgb(kImageSize * kImageSize * 3);
        if (FAILED(converter->CopyPixels(
                nullptr, static_cast<UINT>(kImageSize * 3),
                static_cast<UINT>(rgb.size()), rgb.data()))) {
            throw std::runtime_error("image_pixels_failed");
        }
        constexpr std::array<float, 3> mean{0.48145466F, 0.4578275F,
                                             0.40821073F};
        constexpr std::array<float, 3> standard{0.26862954F, 0.26130258F,
                                                 0.27577711F};
        std::vector<float> values(rgb.size());
        const auto plane = kImageSize * kImageSize;
        for (std::size_t pixel = 0; pixel < plane; ++pixel) {
            for (std::size_t channel = 0; channel < 3; ++channel) {
                values[channel * plane + pixel] =
                    (static_cast<float>(rgb[pixel * 3 + channel]) / 255.0F -
                     mean[channel]) /
                    standard[channel];
            }
        }
        return values;
    }

    std::pair<std::vector<float>, std::vector<float>> evaluate(
        const std::vector<std::int64_t>& tokens,
        const std::vector<float>& pixels) {
        std::scoped_lock lock(mutex_);
        std::vector<std::int64_t> ids(kTextLength, 0);
        std::vector<std::int64_t> mask(kTextLength, 0);
        const auto count = (std::min)(tokens.size(), kTextLength);
        for (std::size_t index = 0; index < count; ++index) {
            ids[index] = tokens[index];
            mask[index] = 1;
        }
        const auto memory =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<std::int64_t, 2> text_shape{
            1, static_cast<std::int64_t>(kTextLength)};
        const std::array<std::int64_t, 4> image_shape{
            1, 3, static_cast<std::int64_t>(kImageSize),
            static_cast<std::int64_t>(kImageSize)};
        std::array<Ort::Value, 3> inputs{
            Ort::Value::CreateTensor<std::int64_t>(
                memory, ids.data(), ids.size(), text_shape.data(),
                text_shape.size()),
            Ort::Value::CreateTensor<float>(
                memory, const_cast<float*>(pixels.data()), pixels.size(),
                image_shape.data(), image_shape.size()),
            Ort::Value::CreateTensor<std::int64_t>(
                memory, mask.data(), mask.size(), text_shape.data(),
                text_shape.size()),
        };
        constexpr std::array<const char*, 3> input_names{
            "input_ids", "pixel_values", "attention_mask"};
        constexpr std::array<const char*, 2> output_names{
            "text_embeds", "image_embeds"};
        auto outputs = session_.Run(
            Ort::RunOptions{nullptr}, input_names.data(), inputs.data(),
            inputs.size(), output_names.data(), output_names.size());
        if (outputs.size() != output_names.size()) {
            throw std::runtime_error("model_output_missing");
        }
        return {copy_output(outputs[0]), copy_output(outputs[1])};
    }

    std::vector<float> copy_output(Ort::Value& output) const {
        if (!output.IsTensor()) {
            throw std::runtime_error("model_output_not_tensor");
        }
        const auto info = output.GetTensorTypeAndShapeInfo();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            info.GetElementCount() != dimension_) {
            throw std::runtime_error("model_output_dimension_mismatch");
        }
        const auto* values = output.GetTensorData<float>();
        return {values, values + dimension_};
    }

    std::size_t dimension_ = 0;
    std::unordered_map<std::wstring, std::int64_t> vocab_;
    Ort::Session session_;
    std::mutex mutex_;
    std::string provider_ = "cpu";
};

class BgeTextRuntime {
public:
    BgeTextRuntime(const std::filesystem::path& model,
                   const std::filesystem::path& vocab,
                   const RuntimeTextModelContract& contract)
        : dimension_(contract.dimension),
          maximum_tokens_(contract.maximum_tokens),
          session_(nullptr) {
        load_vocab(vocab);
        const auto inference_threads = suggestion_cpu_intra_op_threads();
        const auto available = Ort::GetAvailableProviders();
        auto make_options = [&] {
            Ort::SessionOptions options;
            options.SetIntraOpNumThreads(inference_threads);
            options.SetInterOpNumThreads(suggestion_cpu_inter_op_threads());
            options.SetGraphOptimizationLevel(
                GraphOptimizationLevel::ORT_ENABLE_ALL);
            return options;
        };
        auto try_provider = [&](std::string_view provider) {
            try {
                auto options = make_options();
                if (provider == "cuda") {
                    if (!has_provider(available, "CUDAExecutionProvider")) {
                        return false;
                    }
                    append_cuda_provider(options);
                } else if (provider == "directml") {
                    if (!has_provider(available, "DmlExecutionProvider") ||
                        !append_directml_provider(options)) {
                        return false;
                    }
                }
                session_ = Ort::Session(runtime_environment(), model.c_str(),
                                        options);
                provider_ = std::string(provider);
                return true;
            } catch (const std::exception& exception) {
                if (provider != "cpu") {
                    auto message = std::string(provider) + ":" + exception.what();
                    std::replace(message.begin(), message.end(), '\r', ' ');
                    std::replace(message.begin(), message.end(), '\n', ' ');
                    if (message.size() > 320) message.resize(320);
                    fallbacks_.push_back(std::move(message));
                }
                return false;
            }
        };
        if (!try_provider("cuda") && !try_provider("directml")) {
            session_ = Ort::Session(runtime_environment(), model.c_str(),
                                    make_options());
            provider_ = "cpu";
        }
        validate_nodes(contract);
    }

    std::vector<float> text(const std::wstring& value) {
        const auto tokens = tokenize(value);
        std::vector<std::int64_t> mask(tokens.size(), 1);
        std::vector<std::int64_t> token_types(tokens.size(), 0);
        const auto memory =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<std::int64_t, 2> shape{
            1, static_cast<std::int64_t>(tokens.size())};
        std::array<Ort::Value, 3> inputs{
            Ort::Value::CreateTensor<std::int64_t>(
                memory, const_cast<std::int64_t*>(tokens.data()), tokens.size(),
                shape.data(), shape.size()),
            Ort::Value::CreateTensor<std::int64_t>(
                memory, mask.data(), mask.size(), shape.data(), shape.size()),
            Ort::Value::CreateTensor<std::int64_t>(
                memory, token_types.data(), token_types.size(), shape.data(),
                shape.size())};
        constexpr std::array<const char*, 3> input_names{
            "input_ids", "attention_mask", "token_type_ids"};
        constexpr std::array<const char*, 1> output_names{
            "last_hidden_state"};
        std::scoped_lock lock(mutex_);
        auto outputs = session_.Run(
            Ort::RunOptions{nullptr}, input_names.data(), inputs.data(),
            inputs.size(), output_names.data(), output_names.size());
        if (outputs.size() != 1 || !outputs.front().IsTensor()) {
            throw std::runtime_error("runtime_text_output_missing");
        }
        const auto info = outputs.front().GetTensorTypeAndShapeInfo();
        const auto dimensions = info.GetShape();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            dimensions.size() != 3 || dimensions[0] != 1 ||
            dimensions[1] != static_cast<std::int64_t>(tokens.size()) ||
            dimensions[2] != static_cast<std::int64_t>(dimension_)) {
            throw std::runtime_error("runtime_text_output_contract_mismatch");
        }
        const auto* values = outputs.front().GetTensorData<float>();
        std::vector<float> result(values, values + dimension_);
        double squared_norm = 0.0;
        for (const auto value_item : result) {
            squared_norm += static_cast<double>(value_item) * value_item;
        }
        const auto norm = std::sqrt(squared_norm);
        if (!std::isfinite(norm) || norm <= 0.0) {
            throw std::runtime_error("runtime_text_output_not_normalizable");
        }
        for (auto& value_item : result) {
            value_item = static_cast<float>(value_item / norm);
        }
        return result;
    }

    [[nodiscard]] const std::string& provider() const { return provider_; }
    [[nodiscard]] RuntimeProviderDiagnostics diagnostics() const {
        return {provider_, fallbacks_,
                fallbacks_.empty() ? std::string() : fallbacks_.back()};
    }

private:
    void load_vocab(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        std::string line;
        std::int64_t index = 0;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            vocab_.emplace(widen_utf8(line), index++);
        }
        if (vocab_.size() != 21128 || !vocab_.contains(L"[PAD]") ||
            !vocab_.contains(L"[CLS]") || !vocab_.contains(L"[SEP]") ||
            !vocab_.contains(L"[UNK]")) {
            throw std::runtime_error("runtime_text_vocab_invalid");
        }
    }

    void validate_nodes(const RuntimeTextModelContract& contract) const {
        Ort::AllocatorWithDefaultOptions allocator;
        std::vector<std::string> inputs;
        std::vector<std::string> outputs;
        for (std::size_t index = 0; index < session_.GetInputCount(); ++index) {
            inputs.emplace_back(session_.GetInputNameAllocated(index, allocator).get());
        }
        for (std::size_t index = 0; index < session_.GetOutputCount(); ++index) {
            outputs.emplace_back(
                session_.GetOutputNameAllocated(index, allocator).get());
        }
        if (inputs != contract.inputs || outputs != contract.outputs) {
            throw std::runtime_error("runtime_text_node_contract_mismatch");
        }
    }

    std::vector<std::wstring> basic_tokens(std::wstring value) const {
        std::vector<std::wstring> result;
        std::wstring current;
        auto flush = [&] {
            if (!current.empty()) {
                result.push_back(std::move(current));
                current.clear();
            }
        };
        for (auto ch : value) {
            if (ch >= L'A' && ch <= L'Z') {
                ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
            }
            if (std::iswspace(ch)) {
                flush();
            } else if (chinese(ch) || punctuation(ch)) {
                flush();
                result.emplace_back(1, ch);
            } else {
                current.push_back(ch);
            }
        }
        flush();
        return result;
    }

    std::vector<std::int64_t> tokenize(const std::wstring& value) const {
        const auto cls = vocab_.at(L"[CLS]");
        const auto sep = vocab_.at(L"[SEP]");
        const auto unknown = vocab_.at(L"[UNK]");
        std::vector<std::int64_t> result{cls};
        for (const auto& token : basic_tokens(value)) {
            if (result.size() + 1 >= maximum_tokens_) {
                break;
            }
            if (const auto found = vocab_.find(token); found != vocab_.end()) {
                result.push_back(found->second);
                continue;
            }
            std::size_t start = 0;
            std::vector<std::int64_t> pieces;
            while (start < token.size()) {
                std::size_t end = token.size();
                auto found = vocab_.end();
                while (end > start) {
                    auto piece = token.substr(start, end - start);
                    if (start != 0) {
                        piece.insert(0, L"##");
                    }
                    found = vocab_.find(piece);
                    if (found != vocab_.end()) {
                        break;
                    }
                    --end;
                }
                if (found == vocab_.end()) {
                    pieces = {unknown};
                    break;
                }
                pieces.push_back(found->second);
                start = end;
            }
            for (const auto piece : pieces) {
                if (result.size() + 1 >= maximum_tokens_) {
                    break;
                }
                result.push_back(piece);
            }
        }
        result.push_back(sep);
        return result;
    }

    std::size_t dimension_ = 0;
    std::size_t maximum_tokens_ = 0;
    std::unordered_map<std::wstring, std::int64_t> vocab_;
    Ort::Session session_;
    std::mutex mutex_;
    std::string provider_ = "cpu";
    std::vector<std::string> fallbacks_;
};

}  // namespace

std::vector<std::string> preferred_execution_providers(
    const std::vector<std::string>& available_providers) {
    std::vector<std::string> result;
    if (has_provider(available_providers, "CUDAExecutionProvider")) {
        result.emplace_back("cuda");
    }
    if (has_provider(available_providers, "DmlExecutionProvider")) {
        result.emplace_back("directml");
    }
    result.emplace_back("cpu");
    return result;
}

std::vector<std::string> available_execution_providers() {
    return Ort::GetAvailableProviders();
}

EmbeddingIndexCallbacks create_onnxruntime_embedding_callbacks(
    const std::filesystem::path& model_directory,
    const EmbeddingModelContract& contract) {
    const auto runtime = std::make_shared<std::shared_ptr<ChineseClipRuntime>>();
    const auto runtime_mutex = std::make_shared<std::mutex>();
    const auto get_runtime = [=]() {
        std::scoped_lock lock(*runtime_mutex);
        if (!*runtime) {
            *runtime = std::make_shared<ChineseClipRuntime>(
                model_directory / contract.model_filename,
                model_directory / contract.vocab_filename,
                contract.dimension);
        }
        return *runtime;
    };
    return {
        [get_runtime](const auto&, const auto&) {
            return get_runtime()->probe();
        },
        [get_runtime](const auto& path) {
            const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            try {
                auto values = get_runtime()->image(path);
                if (result == S_OK || result == S_FALSE) {
                    CoUninitialize();
                }
                return values;
            } catch (...) {
                if (result == S_OK || result == S_FALSE) {
                    CoUninitialize();
                }
                throw;
            }
        },
        [get_runtime](const auto& text) { return get_runtime()->text(text); },
        [runtime, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            runtime->reset();
        },
        [get_runtime] { return get_runtime()->provider(); },
        [runtime, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            return static_cast<bool>(*runtime);
        },
    };
}

RuntimeTextModelContract default_runtime_text_model_contract() {
    return {
        "Xenova/bge-small-zh-v1.5",
        "75c43b069aac4d136ba6bc1122f995fedcfd2781",
        L"model_int8.onnx",
        L"vocab.txt",
        "https://huggingface.co/Xenova/bge-small-zh-v1.5/resolve/"
        "75c43b069aac4d136ba6bc1122f995fedcfd2781/onnx/model_int8.onnx",
        "https://huggingface.co/Xenova/bge-small-zh-v1.5/resolve/"
        "75c43b069aac4d136ba6bc1122f995fedcfd2781/vocab.txt",
        "b9837c19ce154ff0726d398ee77abbc03a7faf0476c6f93016c84e531be7ebb5",
        "45bbac6b341c319adc98a532532882e91a9cefc0329aa57bac9ae761c27b291c",
        23903394,
        109540,
        512,
        512,
        {"input_ids", "attention_mask", "token_type_ids"},
        {"last_hidden_state"},
    };
}

TextEmbeddingCallbacks create_onnxruntime_text_embedding_callbacks(
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract) {
    const auto runtime = std::make_shared<std::shared_ptr<BgeTextRuntime>>();
    const auto runtime_mutex = std::make_shared<std::mutex>();
    const auto provider = std::make_shared<std::string>("cpu");
    const auto diagnostics =
        std::make_shared<RuntimeProviderDiagnostics>(
            RuntimeProviderDiagnostics{"cpu", {}, {}});
    const auto get_runtime = [=]() {
        std::scoped_lock lock(*runtime_mutex);
        if (!*runtime) {
            *runtime = std::make_shared<BgeTextRuntime>(
                model_directory / contract.model_filename,
                model_directory / contract.vocab_filename, contract);
            *provider = (*runtime)->provider();
            *diagnostics = (*runtime)->diagnostics();
        }
        return *runtime;
    };
    return {
        [get_runtime](const auto& text) { return get_runtime()->text(text); },
        [runtime, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            runtime->reset();
        },
        [provider, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            return *provider;
        },
        [runtime, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            return static_cast<bool>(*runtime);
        },
        [diagnostics, runtime_mutex] {
            std::scoped_lock lock(*runtime_mutex);
            return *diagnostics;
        },
    };
}

}  // namespace ohmymeme
