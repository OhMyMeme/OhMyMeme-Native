#include "ohmymeme/meme_understanding_pipeline.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <string_view>
#include <utility>

namespace ohmymeme {
namespace {

constexpr float kComplexUnderstandingThreshold = 0.65F;
constexpr UINT kFrameSampleSize = 32;

using Microsoft::WRL::ComPtr;

std::vector<unsigned char> frame_sample(IWICImagingFactory* factory,
                                        IWICBitmapFrameDecode* frame) {
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame, kFrameSampleSize, kFrameSampleSize,
                                  WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(
            scaler.Get(), GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0,
            WICBitmapPaletteTypeCustom))) {
        return {};
    }
    std::vector<unsigned char> pixels(
        static_cast<std::size_t>(kFrameSampleSize) * kFrameSampleSize * 4U);
    if (FAILED(converter->CopyPixels(
            nullptr, kFrameSampleSize * 4U, static_cast<UINT>(pixels.size()),
            pixels.data()))) {
        return {};
    }
    return pixels;
}

double frame_difference(const std::vector<unsigned char>& left,
                        const std::vector<unsigned char>& right) {
    if (left.empty() || left.size() != right.size()) {
        return -1.0;
    }
    std::uint64_t total = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        total += static_cast<std::uint64_t>(
            std::abs(static_cast<int>(left[index]) -
                     static_cast<int>(right[index])));
    }
    return static_cast<double>(total) / static_cast<double>(left.size());
}

bool contains_any(const std::string& value,
                  const std::vector<std::string>& terms) {
    return std::any_of(terms.begin(), terms.end(), [&](const auto& term) {
        return value.find(term) != std::string::npos;
    });
}

std::string visual_text(const VisualUnderstanding& visual) {
    std::string result = visual.description;
    for (const auto& label : visual.labels) {
        result += " ";
        result += label;
    }
    return result;
}

bool understanding_conflicts(const OcrResult& ocr,
                             const VisualUnderstanding& visual) {
    std::string ocr_text;
    for (const auto& line : ocr.lines) {
        ocr_text += line.text;
        ocr_text += " ";
    }
    const auto image_text = visual_text(visual);
    const std::array<std::pair<std::vector<std::string>,
                               std::vector<std::string>>, 5>
        opposites{{
            {{{"收到", "同意", "可以", "好的", "确认"}},
             {{"拒绝", "不行", "不要", "反对", "摇头"}}},
            {{{"开心", "高兴", "大笑", "庆祝"}},
             {{"难过", "伤心", "哭", "悲伤"}}},
            {{{"感谢", "谢谢", "辛苦"}},
             {{"辱骂", "生气", "讨厌", "竖中指"}}},
            {{{"欢迎", "你好", "见到你"}},
             {{"再见", "离开", "告别"}}},
            {{{"赞同", "正确", "支持"}},
             {{"质疑", "错误", "反对"}}},
        }};
    return std::any_of(opposites.begin(), opposites.end(), [&](const auto& pair) {
        return (contains_any(ocr_text, pair.first) &&
                contains_any(image_text, pair.second)) ||
               (contains_any(ocr_text, pair.second) &&
                contains_any(image_text, pair.first));
    });
}

}  // namespace

bool requires_complex_understanding(const OcrResult& ocr,
                                    const VisualUnderstanding& visual) {
    return (!ocr.lines.empty() &&
            ocr.confidence < kComplexUnderstandingThreshold) ||
           visual.confidence < kComplexUnderstandingThreshold ||
           understanding_conflicts(ocr, visual);
}

void complete_semantic_defaults(SemanticDocument& document,
                                const OcrResult& ocr,
                                const VisualUnderstanding& visual) {
    if (document.visual_description.empty()) {
        document.visual_description = visual.description;
    }
    if (document.network_meaning.empty()) {
        document.network_meaning = visual.description;
    }
    if (document.semantic_phrases.empty()) {
        document.semantic_phrases = visual.labels;
        for (const auto& line : ocr.lines) {
            if (!line.text.empty()) {
                document.semantic_phrases.push_back(line.text);
            }
        }
    }
    if (document.contexts.empty()) {
        document.contexts = visual.labels;
    }
    document.confidence = (std::max)(
        document.confidence, (std::min)(ocr.confidence, visual.confidence));
}

FrameSelection select_meme_key_frames(const std::filesystem::path& path,
                                      std::size_t maximum_frames) {
    FrameSelection selection;
    if (maximum_frames == 0 || !std::filesystem::is_regular_file(path)) {
        return selection;
    }
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        UINT frame_count = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrameCount(&frame_count)) &&
            frame_count > 0) {
            selection.frame_count = frame_count;
            std::set<std::size_t> indices{0};
            const auto limit = (std::min)(maximum_frames,
                                          static_cast<std::size_t>(frame_count));
            if (limit > 1) {
                indices.insert(frame_count - 1U);
            }
            const auto uniform_limit = limit > 2 ? limit - 1 : limit;
            for (std::size_t slot = 1; indices.size() < uniform_limit &&
                                       slot < uniform_limit;
                 ++slot) {
                const auto index = static_cast<std::size_t>(std::llround(
                    static_cast<double>(slot) * (frame_count - 1U) /
                    static_cast<double>(uniform_limit)));
                indices.insert((std::min)(index,
                                           static_cast<std::size_t>(frame_count - 1U)));
            }

            if (frame_count > 1) {
                ComPtr<IWICBitmapFrameDecode> first;
                std::vector<unsigned char> baseline;
                if (SUCCEEDED(decoder->GetFrame(0, &first))) {
                    baseline = frame_sample(factory.Get(), first.Get());
                }
                double largest = -1.0;
                std::size_t largest_index = 0;
                for (UINT index = 1; index < frame_count; ++index) {
                    ComPtr<IWICBitmapFrameDecode> frame;
                    if (FAILED(decoder->GetFrame(index, &frame))) {
                        continue;
                    }
                    const auto difference = frame_difference(
                        baseline, frame_sample(factory.Get(), frame.Get()));
                    if (difference > largest) {
                        largest = difference;
                        largest_index = index;
                    }
                }
                if (largest >= 0.0) {
                    if (limit >= 3 && indices.size() >= limit &&
                        !indices.contains(largest_index)) {
                        auto replace = indices.lower_bound(frame_count - 1U);
                        if (replace != indices.begin()) {
                            --replace;
                            if (*replace != 0) {
                                indices.erase(replace);
                            }
                        }
                    }
                    if (limit >= 3 || indices.contains(largest_index)) {
                        indices.insert(largest_index);
                    }
                    selection.includes_difference_frame = true;
                }
            }
            selection.indices.assign(indices.begin(), indices.end());
            if (selection.indices.size() > limit) {
                selection.indices.resize(limit);
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return selection;
}

MemeUnderstandingPipeline::MemeUnderstandingPipeline(
    std::string pipeline_version, std::string model_contract,
    MemeUnderstandingProviders providers)
    : pipeline_version_(std::move(pipeline_version)),
      model_contract_(std::move(model_contract)),
      providers_(std::move(providers)) {}

MemeUnderstandingResult MemeUnderstandingPipeline::understand(
    const MemeUnderstandingRequest& request) {
    std::scoped_lock lock(mutex_);
    progress_.items_total = 1;
    progress_.items_done = 0;
    progress_.failures = 0;
    const auto result = understand_one(request, true);
    progress_.stage = result.ok ? IndexBuildStage::ready
                                : IndexBuildStage::error;
    progress_.current_file.clear();
    return result;
}

MemeUnderstandingResult MemeUnderstandingPipeline::understand_one(
    const MemeUnderstandingRequest& request, bool release_after) {
    MemeUnderstandingResult result;
    result.cache_identity = request.file_hash + "|" + pipeline_version_ + "|" +
                            model_contract_;
    if (request.meme_id <= 0 || request.file_hash.empty() ||
        pipeline_version_.empty() || model_contract_.empty() ||
        !providers_.ocr || !providers_.visual || !providers_.fuse) {
        result.failure_reason = "model_contract_unavailable";
        progress_.stage = IndexBuildStage::error;
        progress_.models_resident = false;
        return result;
    }

    progress_.current_file = request.path.filename().string();
    progress_.error.clear();
    progress_.models_resident = true;
    try {
        auto frame_indices = request.frame_indices;
        if (frame_indices.empty() && request.animated) {
            frame_indices = providers_.frames
                                ? providers_.frames(request.path, 5).indices
                                : select_meme_key_frames(request.path, 5).indices;
        }
        if (frame_indices.empty()) {
            frame_indices.push_back(0);
        }
        progress_.stage = IndexBuildStage::ocr;
        const auto ocr = providers_.ocr(request.path, frame_indices);
        progress_.stage = IndexBuildStage::visual_encoding;
        const auto visual = providers_.visual(request.path, frame_indices);

        SemanticDocument detailed;
        if (providers_.vlm && requires_complex_understanding(ocr, visual)) {
            progress_.stage = IndexBuildStage::complex_understanding;
            detailed = providers_.vlm(request.path, ocr, visual);
        }
        complete_semantic_defaults(detailed, ocr, visual);

        progress_.stage = IndexBuildStage::semantic_fusion;
        auto fusion = providers_.fuse(ocr, visual, detailed);
        result.document = std::move(fusion.document);
        result.vectors.ocr = std::move(fusion.ocr_embedding);
        result.vectors.visual = visual.embedding;
        result.vectors.context = result.document.context_embedding;
        result.vectors.fused = result.document.fused_embedding;
        result.document.confidence = std::clamp(result.document.confidence,
                                                0.0F, 1.0F);
        result.ok = true;
        ++progress_.items_done;
    } catch (const std::exception& exception) {
        result.failure_reason = exception.what();
        progress_.error = result.failure_reason;
        ++progress_.failures;
    } catch (...) {
        result.failure_reason = "understanding_failed";
        progress_.error = result.failure_reason;
        ++progress_.failures;
    }
    if (release_after) {
        release_model_memory();
    }
    return result;
}

std::vector<MemeUnderstandingResult>
MemeUnderstandingPipeline::understand_batch(
    const std::vector<MemeUnderstandingRequest>& requests,
    bool release_after) {
    std::scoped_lock lock(mutex_);
    const auto started = std::chrono::steady_clock::now();
    progress_ = {};
    progress_.items_total = requests.size();
    progress_.models_resident = !requests.empty();
    std::vector<MemeUnderstandingResult> results;
    results.reserve(requests.size());
    for (const auto& request : requests) {
        if (providers_.cancelled && providers_.cancelled()) {
            MemeUnderstandingResult cancelled;
            cancelled.failure_reason = "embedding_build_cancelled";
            results.push_back(std::move(cancelled));
            continue;
        }
        results.push_back(understand_one(request, false));
        const auto elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started);
        if (elapsed.count() > 0.0) {
            progress_.items_per_minute =
                static_cast<double>(progress_.items_done) * 60.0 /
                elapsed.count();
        }
    }
    if (release_after) {
        release_model_memory();
    }
    progress_.stage = progress_.failures == 0 ? IndexBuildStage::ready
                                              : IndexBuildStage::error;
    progress_.current_file.clear();
    return results;
}

IndexBuildProgress MemeUnderstandingPipeline::progress() const {
    std::scoped_lock lock(mutex_);
    return progress_;
}

void MemeUnderstandingPipeline::release_model_memory() {
    if (providers_.release_models) {
        providers_.release_models();
    }
    progress_.models_resident = false;
}

bool is_optional_vlm_failure(std::string_view reason) {
    return reason == "vlm_output_invalid" || reason == "vlm_output_empty" ||
           reason == "vlm_output_too_long" || reason == "vlm_input_too_long" ||
           reason == "vlm_resource_exhausted" ||
           reason.find("exceeds max length") != std::string_view::npos ||
           reason.find("input_ids size") != std::string_view::npos;
}

}  // namespace ohmymeme
