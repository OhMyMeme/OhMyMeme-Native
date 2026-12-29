#include "ohmymeme/bge_m3_runtime.h"
#include "ohmymeme/suggestion_build_scheduler.h"

#include "ohmymeme/embedding_index.h"

#include <nlohmann/json.hpp>
#include <onnxruntime_cxx_api.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace ohmymeme {
namespace {

constexpr std::int64_t kBosId = 0;
constexpr std::int64_t kPadId = 1;
constexpr std::int64_t kEosId = 2;
constexpr std::int64_t kUnkId = 3;
constexpr std::int64_t kMaskId = 250001;

std::vector<std::size_t> utf8_boundaries(std::string_view value) {
    std::vector<std::size_t> result{0};
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto lead = static_cast<unsigned char>(value[offset]);
        std::size_t length = 0;
        if (lead < 0x80U) {
            length = 1;
        } else if ((lead & 0xE0U) == 0xC0U) {
            length = 2;
        } else if ((lead & 0xF0U) == 0xE0U) {
            length = 3;
        } else if ((lead & 0xF8U) == 0xF0U) {
            length = 4;
        } else {
            throw std::runtime_error("bge_m3_tokenizer_utf8_invalid");
        }
        if (offset + length > value.size()) {
            throw std::runtime_error("bge_m3_tokenizer_utf8_invalid");
        }
        for (std::size_t index = 1; index < length; ++index) {
            if ((static_cast<unsigned char>(value[offset + index]) & 0xC0U) !=
                0x80U) {
                throw std::runtime_error("bge_m3_tokenizer_utf8_invalid");
            }
        }
        offset += length;
        result.push_back(offset);
    }
    return result;
}

std::string normalized_metaspace(std::string_view text) {
    std::string result = "\xE2\x96\x81";
    bool previous_space = false;
    for (const auto character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n') {
            if (!previous_space && result.size() > 3) {
                result.append("\xE2\x96\x81");
            }
            previous_space = true;
            continue;
        }
        result.push_back(character);
        previous_space = false;
    }
    while (result.size() > 3 &&
           result.ends_with(std::string_view("\xE2\x96\x81", 3))) {
        result.resize(result.size() - 3);
    }
    return result;
}

void append_values(std::ostringstream& stream,
                   const std::vector<std::string>& values) {
    for (const auto& value : values) {
        if (!value.empty()) {
            stream << value << '\n';
        }
    }
}

std::string ocr_document(const OcrResult& ocr) {
    std::ostringstream stream;
    for (const auto& line : ocr.lines) {
        if (!line.text.empty()) {
            stream << line.text << '\n';
        }
    }
    return stream.str();
}

std::string context_document(const VisualUnderstanding& visual,
                             const SemanticDocument& document) {
    std::ostringstream stream;
    stream << document.network_meaning << '\n';
    append_values(stream, document.actions);
    append_values(stream, document.emotions);
    append_values(stream, document.intents);
    append_values(stream, document.contexts);
    append_values(stream, document.negative_contexts);
    append_values(stream, document.semantic_phrases);
    append_values(stream, visual.labels);
    stream << visual.description;
    return stream.str();
}

std::vector<float> normalize(std::vector<float> values,
                             std::size_t dimension) {
    if (values.size() != dimension) {
        return {};
    }
    double squared_norm = 0.0;
    for (const auto value : values) {
        if (!std::isfinite(value)) {
            return {};
        }
        squared_norm += static_cast<double>(value) * value;
    }
    if (squared_norm <= std::numeric_limits<double>::epsilon()) {
        return {};
    }
    const auto inverse = static_cast<float>(1.0 / std::sqrt(squared_norm));
    for (auto& value : values) {
        value *= inverse;
    }
    return values;
}

Ort::Env& bge_environment() {
    static Ort::Env environment(ORT_LOGGING_LEVEL_WARNING, "OhMyMemeBgeM3");
    return environment;
}

bool append_directml(Ort::SessionOptions& options) {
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

Ort::SessionOptions session_options(std::string_view provider) {
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(suggestion_cpu_intra_op_threads());
    options.SetInterOpNumThreads(suggestion_cpu_inter_op_threads());
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    if (provider == "cuda") {
        Ort::CUDAProviderOptions cuda_options;
        cuda_options.Update({{"arena_extend_strategy", "kSameAsRequested"},
                             {"cudnn_conv_algo_search", "DEFAULT"}});
        const auto gpu_limit = suggestion_cuda_gpu_mem_limit(
            sample_suggestion_resource_snapshot());
        if (gpu_limit != 0) {
            cuda_options.Update({{"gpu_mem_limit", std::to_string(gpu_limit)}});
        }
        options.AppendExecutionProvider_CUDA_V2(*cuda_options);
    } else if (provider == "directml" && !append_directml(options)) {
        throw std::runtime_error("directml_provider_unavailable");
    }
    return options;
}

class OnnxState {
public:
    OnnxState(std::filesystem::path model, std::size_t dimension)
        : model_(std::move(model)), dimension_(dimension) {}

    bool load() {
        if (!std::filesystem::is_regular_file(model_)) {
            return false;
        }
        const auto preferred =
            preferred_execution_providers(available_execution_providers());
        for (const auto& provider : preferred) {
            try {
                auto options = session_options(provider);
                auto candidate = std::make_unique<Ort::Session>(
                    bge_environment(), model_.c_str(), options);
                Ort::AllocatorWithDefaultOptions allocator;
                auto input_ids_name =
                    candidate->GetInputNameAllocated(0, allocator);
                auto attention_mask_name =
                    candidate->GetInputNameAllocated(1, allocator);
                auto output_name =
                    candidate->GetOutputNameAllocated(0, allocator);
                if (candidate->GetInputCount() != 2 ||
                    candidate->GetOutputCount() < 1 ||
                    std::string(input_ids_name.get()) != "input_ids" ||
                    std::string(attention_mask_name.get()) !=
                        "attention_mask" ||
                    std::string(output_name.get()) != "last_hidden_state") {
                    continue;
                }
                session_ = std::move(candidate);
                provider_ = provider;
                return true;
            } catch (const std::exception& exception) {
                if (provider == "cpu") {
                    return false;
                }
                auto message = std::string(provider) + ":" + exception.what();
                std::replace(message.begin(), message.end(), '\r', ' ');
                std::replace(message.begin(), message.end(), '\n', ' ');
                if (message.size() > 320) {
                    message.resize(320);
                }
                fallbacks_.push_back(std::move(message));
            }
        }
        return false;
    }

    std::vector<float> infer(const std::vector<std::int64_t>& ids,
                             const std::vector<std::int64_t>& mask) {
        if (!session_ || ids.empty() || ids.size() != mask.size()) {
            return {};
        }
        const std::array<std::int64_t, 2> shape{
            1, static_cast<std::int64_t>(ids.size())};
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,
                                                  OrtMemTypeDefault);
        auto ids_value = Ort::Value::CreateTensor<std::int64_t>(
            memory, const_cast<std::int64_t*>(ids.data()), ids.size(),
            shape.data(), shape.size());
        auto mask_value = Ort::Value::CreateTensor<std::int64_t>(
            memory, const_cast<std::int64_t*>(mask.data()), mask.size(),
            shape.data(), shape.size());
        std::array<Ort::Value, 2> inputs{std::move(ids_value),
                                         std::move(mask_value)};
        constexpr std::array<const char*, 2> input_names{"input_ids",
                                                          "attention_mask"};
        constexpr std::array<const char*, 1> output_names{
            "last_hidden_state"};
        try {
            auto outputs = session_->Run(Ort::RunOptions{nullptr},
                                         input_names.data(), inputs.data(),
                                         inputs.size(), output_names.data(),
                                         output_names.size());
            if (outputs.size() != 1 || !outputs[0].IsTensor()) {
                return {};
            }
            const auto dimensions =
                outputs[0].GetTensorTypeAndShapeInfo().GetShape();
            if (dimensions.size() != 3 || dimensions[0] != 1 ||
                dimensions[1] != static_cast<std::int64_t>(ids.size()) ||
                dimensions[2] != static_cast<std::int64_t>(dimension_)) {
                return {};
            }
            const auto* values = outputs[0].GetTensorData<float>();
            return {values, values + dimension_};
        } catch (...) {
            return {};
        }
    }

    void release() {
        session_.reset();
        provider_ = "unavailable";
    }

    std::string provider() const { return provider_; }

    RuntimeProviderDiagnostics diagnostics() const {
        return {provider_, fallbacks_,
                fallbacks_.empty() ? std::string() : fallbacks_.back()};
    }

private:
    std::filesystem::path model_;
    std::size_t dimension_ = 0;
    std::unique_ptr<Ort::Session> session_;
    std::string provider_ = "unavailable";
    std::vector<std::string> fallbacks_;
};

}  // namespace

BgeM3Tokenizer::BgeM3Tokenizer(std::filesystem::path tokenizer,
                               std::size_t maximum_tokens)
    : maximum_tokens_(maximum_tokens) {
    if (maximum_tokens_ < 2) {
        throw std::runtime_error("bge_m3_maximum_tokens_invalid");
    }
    std::ifstream input(tokenizer, std::ios::binary);
    if (!input) {
        throw std::runtime_error("bge_m3_tokenizer_missing");
    }
    nlohmann::json document;
    try {
        input >> document;
    } catch (const nlohmann::json::exception&) {
        throw std::runtime_error("bge_m3_tokenizer_invalid");
    }
    const auto model = document.find("model");
    const auto pre_tokenizer = document.find("pre_tokenizer");
    if (model == document.end() || !model->is_object() ||
        model->value("type", "") != "Unigram" ||
        model->value("unk_id", -1) != kUnkId ||
        pre_tokenizer == document.end() || !pre_tokenizer->is_object() ||
        pre_tokenizer->value("type", "") != "Metaspace" ||
        pre_tokenizer->value("replacement", "") != "\xE2\x96\x81" ||
        pre_tokenizer->value("prepend_scheme", "") != "always") {
        throw std::runtime_error("bge_m3_tokenizer_contract_mismatch");
    }
    const auto vocab = model->find("vocab");
    if (vocab == model->end() || !vocab->is_array() || vocab->size() < 8) {
        throw std::runtime_error("bge_m3_tokenizer_vocab_invalid");
    }
    vocabulary_.reserve(vocab->size());
    std::vector<std::string> special_tokens;
    special_tokens.reserve(4);
    for (std::size_t index = 0; index < vocab->size(); ++index) {
        const auto& item = (*vocab)[index];
        if (!item.is_array() || item.size() != 2 || !item[0].is_string() ||
            !item[1].is_number()) {
            throw std::runtime_error("bge_m3_tokenizer_vocab_invalid");
        }
        auto text = item[0].get<std::string>();
        if (index < 4) {
            special_tokens.push_back(text);
        }
        Piece piece{std::move(text), item[1].get<float>(),
                    static_cast<std::int64_t>(index)};
        const auto existing = vocabulary_.find(piece.text);
        if (existing == vocabulary_.end() ||
            piece.score > existing->second.score) {
            vocabulary_.insert_or_assign(piece.text, std::move(piece));
        }
    }
    if (special_tokens !=
        std::vector<std::string>{"<s>", "<pad>", "</s>", "<unk>"}) {
        throw std::runtime_error("bge_m3_special_tokens_invalid");
    }
}

std::vector<std::int64_t> BgeM3Tokenizer::encode(
    std::string_view text) const {
    const auto normalized = normalized_metaspace(text);
    const auto boundaries = utf8_boundaries(normalized);
    const auto count = boundaries.size() - 1;
    struct Candidate {
        float score = -std::numeric_limits<float>::infinity();
        std::size_t previous = 0;
        std::int64_t id = kUnkId;
    };
    std::vector<Candidate> best(count + 1);
    best[0].score = 0.0F;
    for (std::size_t start = 0; start < count; ++start) {
        if (!std::isfinite(best[start].score)) {
            continue;
        }
        bool matched = false;
        for (std::size_t end = start + 1; end <= count; ++end) {
            const auto bytes = boundaries[start];
            const auto length = boundaries[end] - bytes;
            const auto piece = vocabulary_.find(
                normalized.substr(bytes, length));
            if (piece == vocabulary_.end() ||
                piece->second.id <= kUnkId ||
                piece->second.id == kMaskId) {
                continue;
            }
            const auto score = best[start].score + piece->second.score;
            if (score > best[end].score) {
                best[end] = {score, start, piece->second.id};
            }
            matched = true;
        }
        if (!matched || !std::isfinite(best[start + 1].score)) {
            const auto score = best[start].score - 100.0F;
            if (score > best[start + 1].score) {
                best[start + 1] = {score, start, kUnkId};
            }
        }
    }
    if (!std::isfinite(best[count].score)) {
        return {kBosId, kUnkId, kEosId};
    }
    std::vector<std::int64_t> pieces;
    for (auto cursor = count; cursor > 0; cursor = best[cursor].previous) {
        pieces.push_back(best[cursor].id);
    }
    std::reverse(pieces.begin(), pieces.end());
    if (pieces.size() > maximum_tokens_ - 2) {
        pieces.resize(maximum_tokens_ - 2);
    }
    pieces.insert(pieces.begin(), kBosId);
    pieces.push_back(kEosId);
    return pieces;
}

std::int64_t BgeM3Tokenizer::bos_id() const { return kBosId; }
std::int64_t BgeM3Tokenizer::pad_id() const { return kPadId; }
std::int64_t BgeM3Tokenizer::eos_id() const { return kEosId; }
std::int64_t BgeM3Tokenizer::unk_id() const { return kUnkId; }
std::int64_t BgeM3Tokenizer::mask_id() const { return kMaskId; }

class BgeM3Runtime::Impl {
public:
    Impl(BgeM3RuntimeContract contract, BgeM3RuntimeCallbacks callbacks)
        : contract_(std::move(contract)), callbacks_(std::move(callbacks)) {
        if (contract_.dimension != 1024 || contract_.maximum_tokens < 2) {
            throw std::runtime_error("bge_m3_contract_invalid");
        }
        try {
            tokenizer_.emplace(contract_.tokenizer, contract_.maximum_tokens);
        } catch (...) {
            tokenizer_.reset();
        }
        if (!callbacks_.load && !callbacks_.infer && !callbacks_.release &&
            !callbacks_.execution_provider) {
            onnx_ = std::make_unique<OnnxState>(contract_.model,
                                                contract_.dimension);
            callbacks_.load = [this] { return onnx_->load(); };
            callbacks_.infer = [this](const auto& ids, const auto& mask) {
                return onnx_->infer(ids, mask);
            };
            callbacks_.release = [this] { onnx_->release(); };
            callbacks_.execution_provider = [this] {
                return onnx_->provider();
            };
        }
    }

    std::vector<float> embed(std::string_view text) {
        std::scoped_lock lock(mutex_);
        if (!tokenizer_ || text.empty() || !complete_callbacks()) {
            return {};
        }
        if (!resident_) {
            try {
                resident_ = callbacks_.load();
            } catch (...) {
                resident_ = false;
            }
            if (!resident_) {
                return {};
            }
        }
        try {
            const auto ids = tokenizer_->encode(text);
            const std::vector<std::int64_t> mask(ids.size(), 1);
            return normalize(callbacks_.infer(ids, mask), contract_.dimension);
        } catch (...) {
            return {};
        }
    }

    BgeM3FusionResult fuse(const OcrResult& ocr,
                           const VisualUnderstanding& visual,
                           const SemanticDocument& detailed) {
        BgeM3FusionResult result;
        result.document = detailed;
        result.document.ocr_text = ocr_document(ocr);
        if (!result.document.ocr_text.empty() &&
            result.document.ocr_text.back() == '\n') {
            result.document.ocr_text.pop_back();
        }
        result.document.visual_description = visual.description;
        const auto context = context_document(visual, result.document);
        std::ostringstream combined;
        combined << result.document.ocr_text << '\n'
                 << visual.description << '\n';
        append_values(combined, visual.labels);
        combined << context;
        result.ocr_embedding = embed(result.document.ocr_text.empty()
                                         ? "image_without_ocr_text"
                                         : result.document.ocr_text);
        result.document.context_embedding = embed(context);
        result.document.fused_embedding = embed(combined.str());
        return result;
    }

    bool resident() const {
        std::scoped_lock lock(mutex_);
        return resident_;
    }

    std::string provider() const {
        std::scoped_lock lock(mutex_);
        if (!resident_ || !callbacks_.execution_provider) {
            return "unavailable";
        }
        try {
            return callbacks_.execution_provider();
        } catch (...) {
            return "unavailable";
        }
    }

    RuntimeProviderDiagnostics diagnostics() const {
        std::scoped_lock lock(mutex_);
        if (onnx_) {
            return onnx_->diagnostics();
        }
        if (!resident_ || !callbacks_.execution_provider) {
            return {};
        }
        try {
            return {callbacks_.execution_provider(), {}, {}};
        } catch (...) {
            return {};
        }
    }

    void release() {
        std::scoped_lock lock(mutex_);
        if (resident_ && callbacks_.release) {
            try {
                callbacks_.release();
            } catch (...) {
            }
        }
        resident_ = false;
    }

private:
    bool complete_callbacks() const {
        return callbacks_.load && callbacks_.infer && callbacks_.release &&
               callbacks_.execution_provider;
    }

    BgeM3RuntimeContract contract_;
    BgeM3RuntimeCallbacks callbacks_;
    std::optional<BgeM3Tokenizer> tokenizer_;
    std::unique_ptr<OnnxState> onnx_;
    mutable std::mutex mutex_;
    bool resident_ = false;
};

BgeM3Runtime::BgeM3Runtime(BgeM3RuntimeContract contract,
                           BgeM3RuntimeCallbacks callbacks)
    : impl_(std::make_unique<Impl>(std::move(contract),
                                  std::move(callbacks))) {}

BgeM3Runtime::~BgeM3Runtime() { impl_->release(); }

std::vector<float> BgeM3Runtime::embed(std::string_view text) {
    return impl_->embed(text);
}

BgeM3FusionResult BgeM3Runtime::fuse(
    const OcrResult& ocr, const VisualUnderstanding& visual,
    const SemanticDocument& detailed) {
    return impl_->fuse(ocr, visual, detailed);
}

bool BgeM3Runtime::resident() const { return impl_->resident(); }

std::string BgeM3Runtime::execution_provider() const {
    return impl_->provider();
}

RuntimeProviderDiagnostics BgeM3Runtime::provider_diagnostics() const {
    return impl_->diagnostics();
}

void BgeM3Runtime::release() { impl_->release(); }

}  // namespace ohmymeme
