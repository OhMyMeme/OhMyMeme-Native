#include "ohmymeme/media_transform.h"

#include "ohmymeme/import_service.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl.h>

#include <lzma.h>
#include <openssl/evp.h>
#include <webp/encode.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

struct Pixels {
    UINT width = 0;
    UINT height = 0;
    std::vector<unsigned char> bgra;
};

std::vector<unsigned char> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::error_code error;
    const auto length = std::filesystem::file_size(path, error);
    if (error || length == 0 ||
        length > (std::numeric_limits<std::size_t>::max)()) {
        return {};
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) {
        return {};
    }
    return bytes;
}

bool write_file(const std::filesystem::path& path,
                const std::vector<unsigned char>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(output);
}

std::string md5_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_md5(), nullptr) != 1) {
        return {};
    }
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && EVP_DigestUpdate(context.get(), buffer.data(),
                                          static_cast<std::size_t>(count)) != 1) {
            return {};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1) {
        return {};
    }
    std::ostringstream value;
    value << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < size; ++index) {
        value << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return value.str();
}

Pixels decode_pixels(const std::filesystem::path& path, int maximum_size) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    Pixels result;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame))) {
            if (uninitialize) {
                CoUninitialize();
            }
            return result;
        }
        UINT source_width = 0;
        UINT source_height = 0;
        if (FAILED(frame->GetSize(&source_width, &source_height)) ||
            source_width == 0 || source_height == 0) {
            if (uninitialize) {
                CoUninitialize();
            }
            return result;
        }
        result.width = source_width;
        result.height = source_height;
        if (maximum_size > 0 &&
            (source_width > static_cast<UINT>(maximum_size) ||
             source_height > static_cast<UINT>(maximum_size))) {
            const double scale =
                static_cast<double>(maximum_size) /
                static_cast<double>((std::max)(source_width, source_height));
            result.width = (std::max)(1U, static_cast<UINT>(source_width * scale));
            result.height =
                (std::max)(1U, static_cast<UINT>(source_height * scale));
        }

        ComPtr<IWICBitmapSource> bitmap_source;
        ComPtr<IWICBitmapScaler> scaler;
        if (result.width != source_width || result.height != source_height) {
            if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
                FAILED(scaler->Initialize(frame.Get(), result.width,
                                          result.height,
                                          WICBitmapInterpolationModeFant))) {
                if (uninitialize) {
                    CoUninitialize();
                }
                return {};
            }
            bitmap_source = scaler;
        } else {
            bitmap_source = frame;
        }
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(
                bitmap_source.Get(), GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0,
                WICBitmapPaletteTypeCustom))) {
            if (uninitialize) {
                CoUninitialize();
            }
            return {};
        }
        const auto stride = result.width * 4U;
        result.bgra.resize(static_cast<std::size_t>(stride) * result.height);
        if (FAILED(converter->CopyPixels(
                nullptr, stride, static_cast<UINT>(result.bgra.size()),
                result.bgra.data()))) {
            result = {};
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return result;
}

bool encode_webp(const Pixels& pixels, const std::filesystem::path& path) {
    if (pixels.bgra.empty()) {
        return false;
    }
    unsigned char* encoded = nullptr;
    const auto size = WebPEncodeBGRA(
        pixels.bgra.data(), static_cast<int>(pixels.width),
        static_cast<int>(pixels.height), static_cast<int>(pixels.width * 4U),
        90.0F, &encoded);
    if (size == 0 || encoded == nullptr) {
        return false;
    }
    std::vector<unsigned char> bytes(encoded, encoded + size);
    WebPFree(encoded);
    return write_file(path, bytes);
}

bool encode_gif(const std::filesystem::path& source,
                const std::filesystem::path& destination) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    bool success = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> source_frame;
        ComPtr<IWICFormatConverter> converter;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        IPropertyBag2* options = nullptr;
        UINT width = 0;
        UINT height = 0;
        WICPixelFormatGUID format = GUID_WICPixelFormat8bppIndexed;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(
                source.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &source_frame)) &&
            SUCCEEDED(source_frame->GetSize(&width, &height)) &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(
                source_frame.Get(), GUID_WICPixelFormat8bppIndexed,
                WICBitmapDitherTypeErrorDiffusion, nullptr, 0.0,
                WICBitmapPaletteTypeMedianCut)) &&
            SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(destination.c_str(),
                                                     GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatGif, nullptr,
                                             &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(),
                                          WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) &&
            SUCCEEDED(frame->Initialize(options)) &&
            SUCCEEDED(frame->SetSize(width, height)) &&
            SUCCEEDED(frame->SetPixelFormat(&format)) &&
            SUCCEEDED(frame->WriteSource(converter.Get(), nullptr)) &&
            SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
            success = true;
        }
        if (options != nullptr) {
            options->Release();
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return success;
}

void append_big32(std::vector<unsigned char>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<unsigned char>(value >> 24U));
    bytes.push_back(static_cast<unsigned char>(value >> 16U));
    bytes.push_back(static_cast<unsigned char>(value >> 8U));
    bytes.push_back(static_cast<unsigned char>(value));
}

std::uint32_t read_big32(const unsigned char* bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24U) |
           (static_cast<std::uint32_t>(bytes[1]) << 16U) |
           (static_cast<std::uint32_t>(bytes[2]) << 8U) |
           static_cast<std::uint32_t>(bytes[3]);
}

bool append_stg3(const std::filesystem::path& gif,
                 const std::filesystem::path& original,
                 const std::filesystem::path& destination) {
    auto gif_bytes = read_file(gif);
    const auto original_bytes = read_file(original);
    if (gif_bytes.empty() || gif_bytes.back() != 0x3b ||
        original_bytes.empty()) {
        return false;
    }
    auto extension = original.extension().string();
    if (!extension.empty() && extension.front() == '.') {
        extension.erase(extension.begin());
    }
    if (extension.size() > 255) {
        return false;
    }
    std::vector<unsigned char> raw;
    raw.reserve(1 + extension.size() + original_bytes.size());
    raw.push_back(static_cast<unsigned char>(extension.size()));
    raw.insert(raw.end(), extension.begin(), extension.end());
    raw.insert(raw.end(), original_bytes.begin(), original_bytes.end());

    std::vector<unsigned char> compressed(lzma_stream_buffer_bound(raw.size()));
    std::size_t compressed_size = 0;
    if (lzma_easy_buffer_encode(9, LZMA_CHECK_CRC64, nullptr, raw.data(),
                                raw.size(), compressed.data(),
                                &compressed_size, compressed.size()) != LZMA_OK) {
        return false;
    }
    compressed.resize(compressed_size);
    gif_bytes.insert(gif_bytes.end(), {'S', 'T', 'G', '3', 0});
    append_big32(gif_bytes, static_cast<std::uint32_t>(raw.size()));
    gif_bytes.insert(gif_bytes.end(), compressed.begin(), compressed.end());
    return write_file(destination, gif_bytes);
}

bool equal_files(const std::filesystem::path& left,
                 const std::filesystem::path& right) {
    std::error_code left_error;
    std::error_code right_error;
    const auto left_size = std::filesystem::file_size(left, left_error);
    const auto right_size = std::filesystem::file_size(right, right_error);
    if (left_error || right_error || left_size != right_size) {
        return false;
    }
    std::ifstream left_input(left, std::ios::binary);
    std::ifstream right_input(right, std::ios::binary);
    if (!left_input || !right_input) {
        return false;
    }
    std::array<char, 65536> left_buffer{};
    std::array<char, 65536> right_buffer{};
    while (left_input && right_input) {
        left_input.read(left_buffer.data(),
                        static_cast<std::streamsize>(left_buffer.size()));
        right_input.read(right_buffer.data(),
                         static_cast<std::streamsize>(right_buffer.size()));
        const auto left_count = left_input.gcount();
        const auto right_count = right_input.gcount();
        if (left_count != right_count ||
            !std::equal(left_buffer.begin(),
                        left_buffer.begin() + left_count,
                        right_buffer.begin())) {
            return false;
        }
    }
    return left_input.eof() && right_input.eof();
}

bool activate(const std::filesystem::path& temporary,
              const std::filesystem::path& destination) {
    if (MoveFileExW(temporary.c_str(), destination.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::error_code error;
    std::filesystem::remove(temporary, error);
    return false;
}

bool decode_lzma_payload(const unsigned char* input, std::size_t input_size,
                         std::uint32_t expected_size,
                         std::vector<unsigned char>& output) {
    if (expected_size == 0 || expected_size > 512U * 1024U * 1024U) {
        return false;
    }
    output.resize(expected_size);
    std::uint64_t memory_limit = UINT64_MAX;
    std::size_t input_position = 0;
    std::size_t output_position = 0;
    if (lzma_stream_buffer_decode(
            &memory_limit, 0, nullptr, input, &input_position, input_size,
            output.data(), &output_position, output.size()) != LZMA_OK ||
        input_position != input_size || output_position != output.size()) {
        output.clear();
        return false;
    }
    return true;
}

Pixels decode_gray_pixels(const std::filesystem::path& path) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    Pixels result;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        UINT width = 0;
        UINT height = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(frame->GetSize(&width, &height)) &&
            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(
                frame.Get(), GUID_WICPixelFormat8bppGray,
                WICBitmapDitherTypeNone, nullptr, 0.0,
                WICBitmapPaletteTypeCustom))) {
            result.width = width;
            result.height = height;
            result.bgra.resize(static_cast<std::size_t>(width) * height);
            if (FAILED(converter->CopyPixels(
                    nullptr, width, static_cast<UINT>(result.bgra.size()),
                    result.bgra.data()))) {
                result = {};
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return result;
}

bool write_png(const std::filesystem::path& destination, const Pixels& pixels,
               bool grayscale) {
    if (pixels.width == 0 || pixels.height == 0 || pixels.bgra.empty()) {
        return false;
    }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    bool success = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        IPropertyBag2* options = nullptr;
        WICPixelFormatGUID format = grayscale ? GUID_WICPixelFormat8bppGray
                                              : GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(destination.c_str(),
                                                     GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                             &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(),
                                          WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) &&
            SUCCEEDED(frame->Initialize(options)) &&
            SUCCEEDED(frame->SetSize(pixels.width, pixels.height)) &&
            SUCCEEDED(frame->SetPixelFormat(&format))) {
            const UINT stride = grayscale ? pixels.width : pixels.width * 4U;
            const auto size = static_cast<UINT>(pixels.bgra.size());
            success = SUCCEEDED(frame->WritePixels(pixels.height, stride, size,
                                                   const_cast<BYTE*>(pixels.bgra.data()))) &&
                      SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
        }
        if (options != nullptr) {
            options->Release();
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return success;
}

bool decode_delta_stg3(const std::vector<unsigned char>& gif_bytes,
                       unsigned char mode, const std::vector<unsigned char>& blob,
                       const std::filesystem::path& destination) {
    const auto temporary_root = std::filesystem::temp_directory_path();
    const auto nonce = std::to_wstring(GetTickCount64());
    const auto gif_path = temporary_root / (L"ohmm_stg3_" + nonce + L".gif");
    const auto webp_path = temporary_root / (L"ohmm_stg3_" + nonce + L".webp");
    std::error_code error;
    if (!write_file(gif_path, gif_bytes)) {
        return false;
    }
    auto cleanup = [&] {
        std::filesystem::remove(gif_path, error);
        std::filesystem::remove(webp_path, error);
    };

    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<unsigned char> body;
    Pixels stored;
    if (mode == 1 || mode == 3 || mode == 5) {
        if (blob.size() < 5 ||
            !decode_lzma_payload(blob.data() + 5, blob.size() - 5,
                                 read_big32(blob.data() + 1), body) ||
            body.size() < 8) {
            cleanup();
            return false;
        }
        width = read_big32(body.data());
        height = read_big32(body.data() + 4);
        if (width == 0 || height == 0) {
            cleanup();
            return false;
        }
    } else {
        if (blob.size() < 9 ||
            !write_file(webp_path,
                        std::vector<unsigned char>(blob.begin() + 9,
                                                   blob.end()))) {
            cleanup();
            return false;
        }
        width = read_big32(blob.data() + 1);
        height = read_big32(blob.data() + 5);
        stored = (mode == 6) ? decode_gray_pixels(webp_path)
                             : decode_pixels(webp_path, 0);
        if (stored.width != width || stored.height != height) {
            cleanup();
            return false;
        }
    }

    const auto gif = (mode == 5 || mode == 6) ? decode_gray_pixels(gif_path)
                                               : decode_pixels(gif_path, 0);
    if (gif.width != width || gif.height != height) {
        cleanup();
        return false;
    }
    Pixels restored;
    restored.width = width;
    restored.height = height;
    if (mode == 5 || mode == 6) {
        const auto delta = (mode == 5)
                               ? std::vector<unsigned char>(body.begin() + 8,
                                                            body.end())
                               : [&] {
                                     std::vector<unsigned char> value(stored.bgra.size());
                                     for (std::size_t i = 0; i < value.size(); ++i) {
                                         value[i] = static_cast<unsigned char>(
                                             stored.bgra[i] - 128U);
                                     }
                                     return value;
                                 }();
        if (delta.size() != static_cast<std::size_t>(width) * height) {
            cleanup();
            return false;
        }
        restored.bgra.resize(delta.size());
        for (std::size_t i = 0; i < delta.size(); ++i) {
            restored.bgra[i] = static_cast<unsigned char>(gif.bgra[i] + delta[i]);
        }
        cleanup();
        return write_png(destination, restored, true);
    }

    const auto pixels_count = static_cast<std::size_t>(width) * height;
    const auto channels = 3U;
    std::vector<unsigned char> delta;
    std::vector<unsigned char> alpha;
    if (mode == 1) {
        delta.assign(body.begin() + 8, body.end());
    } else if (mode == 3) {
        if (body.size() < 8 + pixels_count * 4U) {
            cleanup();
            return false;
        }
        delta.assign(body.begin() + 8,
                     body.begin() + 8 + pixels_count * channels);
        alpha.assign(body.begin() + 8 + pixels_count * channels, body.end());
    } else if (mode == 2) {
        delta.resize(stored.bgra.size() / 4U * 3U);
        for (std::size_t i = 0, j = 0; i < stored.bgra.size(); i += 4, j += 3) {
            delta[j] = static_cast<unsigned char>(stored.bgra[i + 2] - 128U);
            delta[j + 1] = static_cast<unsigned char>(stored.bgra[i + 1] - 128U);
            delta[j + 2] = static_cast<unsigned char>(stored.bgra[i] - 128U);
        }
    } else {
        if (stored.bgra.size() != pixels_count * 4U) {
            cleanup();
            return false;
        }
        delta.resize(pixels_count * channels);
        alpha.resize(pixels_count);
        for (std::size_t i = 0, j = 0, k = 0; i < stored.bgra.size(); i += 4,
                         j += 3, ++k) {
            delta[j] = static_cast<unsigned char>(stored.bgra[i + 2] - 128U);
            delta[j + 1] = static_cast<unsigned char>(stored.bgra[i + 1] - 128U);
            delta[j + 2] = static_cast<unsigned char>(stored.bgra[i] - 128U);
            alpha[k] = stored.bgra[i + 3];
        }
    }
    if (delta.size() != pixels_count * channels ||
        (!alpha.empty() && alpha.size() != pixels_count) ||
        gif.bgra.size() != pixels_count * 4U) {
        cleanup();
        return false;
    }
    restored.bgra.resize(pixels_count * 4U);
    for (std::size_t i = 0, j = 0, k = 0; i < restored.bgra.size(); i += 4,
                     j += 3, ++k) {
        restored.bgra[i] = static_cast<unsigned char>(gif.bgra[i] + delta[j + 2]);
        restored.bgra[i + 1] = static_cast<unsigned char>(gif.bgra[i + 1] + delta[j + 1]);
        restored.bgra[i + 2] = static_cast<unsigned char>(gif.bgra[i + 2] + delta[j]);
        restored.bgra[i + 3] = alpha.empty() ? 255U : alpha[k];
    }
    cleanup();
    return write_png(destination, restored, false);
}

}  // namespace

bool decode_stg3(const std::filesystem::path& source,
                 const std::filesystem::path& destination) {
    const auto bytes = read_file(source);
    const std::array<unsigned char, 4> magic{'S', 'T', 'G', '3'};
    const auto position = std::find_end(bytes.begin(), bytes.end(), magic.begin(),
                                        magic.end());
    if (position == bytes.end()) {
        return false;
    }
    const auto offset = static_cast<std::size_t>(position - bytes.begin());
    if (offset + 5 > bytes.size()) {
        return false;
    }
    const auto mode = bytes[offset + 4];
    const std::vector<unsigned char> blob(bytes.begin() + offset + 4,
                                          bytes.end());
    if (mode >= 1 && mode <= 6) {
        const std::vector<unsigned char> gif_bytes(bytes.begin(), bytes.begin() + offset);
        std::filesystem::path output = destination;
        if (!output.has_extension()) {
            output += L".png";
        }
        return decode_delta_stg3(gif_bytes, mode, blob, output);
    }
    if (mode != 0 || offset + 9 > bytes.size()) {
        return false;
    }
    const auto raw_size = read_big32(bytes.data() + offset + 5);
    std::vector<unsigned char> raw(raw_size);
    std::uint64_t memory_limit = UINT64_MAX;
    std::size_t input_position = 0;
    std::size_t output_position = 0;
    const auto* input = bytes.data() + offset + 9;
    const auto input_size = bytes.size() - offset - 9;
    if (lzma_stream_buffer_decode(
            &memory_limit, 0, nullptr, input, &input_position, input_size,
            raw.data(), &output_position, raw.size()) != LZMA_OK ||
        input_position != input_size || output_position != raw.size() ||
        raw.empty()) {
        return false;
    }
    const auto extension_size = raw.front();
    if (1U + extension_size > raw.size()) {
        return false;
    }
    std::filesystem::path output = destination;
    if (!output.has_extension() && extension_size > 0) {
        output += L"." + std::filesystem::path(std::string(
                              raw.begin() + 1,
                              raw.begin() + 1 + extension_size))
                              .wstring();
    }
    std::vector<unsigned char> original(raw.begin() + 1 + extension_size,
                                        raw.end());
    return !original.empty() && write_file(output, original);
}

std::filesystem::path prepare_copy_image(
    const std::filesystem::path& source, int mode, int maximum_size,
    const std::filesystem::path& temporary_directory) {
    if (mode < 1 || mode > 3) {
        return source;
    }
    const auto info = probe_image(source);
    if (!info.valid || info.animated) {
        return source;
    }
    try {
        std::filesystem::create_directories(temporary_directory);
        const auto hash = md5_file(source);
        if (hash.empty()) {
            return source;
        }
        std::filesystem::path destination;
        if (mode == 1) {
            destination = temporary_directory /
                          (L"ohmm_resize_" + std::filesystem::path(hash).wstring() +
                           L"_" + std::to_wstring((std::max)(1, maximum_size)) +
                           L"_q90_v1.webp");
            const auto cached = probe_image(destination);
            if (cached.valid && cached.extension == ".webp" &&
                cached.width <= (std::max)(1, maximum_size) &&
                cached.height <= (std::max)(1, maximum_size)) {
                return destination;
            }
            auto temporary = destination;
            temporary += L".tmp";
            const auto pixels =
                decode_pixels(source, (std::max)(1, maximum_size));
            if (encode_webp(pixels, temporary) &&
                activate(temporary, destination)) {
                return destination;
            }
        } else if (mode == 2) {
            destination = temporary_directory /
                          (L"ohmm_gif_" + std::filesystem::path(hash).wstring() +
                           L"_v1.gif");
            const auto cached = probe_image(destination);
            if (cached.valid && cached.extension == ".gif" &&
                cached.width == info.width && cached.height == info.height &&
                !cached.animated) {
                return destination;
            }
            auto temporary = destination;
            temporary += L".tmp.gif";
            if (encode_gif(source, temporary) &&
                activate(temporary, destination)) {
                return destination;
            }
        } else {
            destination = temporary_directory /
                          (L"ohmm_stego_" + std::filesystem::path(hash).wstring() +
                           L"_v1.gif");
            auto validation = destination;
            validation += L".validation";
            if (decode_stg3(destination, validation) &&
                equal_files(validation, source)) {
                std::error_code error;
                std::filesystem::remove(validation, error);
                return destination;
            }
            std::error_code error;
            std::filesystem::remove(validation, error);
            auto base = destination;
            base += L".base.gif";
            auto temporary = destination;
            temporary += L".tmp";
            const bool encoded = encode_gif(source, base) &&
                                 append_stg3(base, source, temporary) &&
                                 activate(temporary, destination);
            std::filesystem::remove(base, error);
            if (encoded) {
                return destination;
            }
        }
    } catch (...) {
    }
    return source;
}

}  // namespace ohmymeme
