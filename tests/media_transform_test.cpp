#include "ohmymeme/media_transform.h"

#include "ohmymeme/import_service.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

std::vector<unsigned char> read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

std::vector<unsigned char> read_pixels(const std::filesystem::path& path) {
    using Microsoft::WRL::ComPtr;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    std::vector<unsigned char> pixels;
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
                frame.Get(), GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0,
                WICBitmapPaletteTypeCustom))) {
            pixels.resize(static_cast<std::size_t>(width) * height * 4U);
            if (FAILED(converter->CopyPixels(
                    nullptr, width * 4U, static_cast<UINT>(pixels.size()),
                    pixels.data()))) {
                pixels.clear();
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return pixels;
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeMediaTransformTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto source = std::filesystem::path(TEST_FIXTURE_ROOT) /
                        L"cache" / L"a.png";

    if (ohmymeme::prepare_copy_image(source, 0, 2, root) != source) {
        return 10;
    }

    const auto webp = ohmymeme::prepare_copy_image(source, 1, 2, root);
    const auto webp_info = ohmymeme::probe_image(webp);
    if (webp.extension() != L".webp" || !webp_info.valid ||
        webp_info.width > 2 || webp_info.height > 2) {
        return 11;
    }

    const auto gif = ohmymeme::prepare_copy_image(source, 2, 2, root);
    const auto gif_info = ohmymeme::probe_image(gif);
    if (gif.extension() != L".gif" || !gif_info.valid || gif_info.width != 4 ||
        gif_info.height != 3 || gif_info.animated) {
        return 12;
    }

    const auto stego = ohmymeme::prepare_copy_image(source, 3, 2, root);
    const auto stego_bytes = read_bytes(stego);
    const std::array<unsigned char, 4> magic{'S', 'T', 'G', '3'};
    if (stego.extension() != L".gif" || stego_bytes.size() < 10 ||
        std::search(stego_bytes.begin(), stego_bytes.end(), magic.begin(),
                    magic.end()) ==
            stego_bytes.end()) {
        return 13;
    }
    const auto restored = root / L"restored.png";
    if (!ohmymeme::decode_stg3(stego, restored) ||
        read_bytes(restored) != read_bytes(source)) {
        return 14;
    }

    const auto cached = ohmymeme::prepare_copy_image(source, 3, 2, root);
    if (cached != stego) {
        return 15;
    }
    {
        std::ofstream corrupt(stego, std::ios::binary | std::ios::trunc);
        corrupt << "bad";
    }
    const auto rebuilt = ohmymeme::prepare_copy_image(source, 3, 2, root);
    if (rebuilt != stego || !ohmymeme::decode_stg3(rebuilt, restored) ||
        read_bytes(restored) != read_bytes(source)) {
        return 16;
    }

    const auto animated = std::filesystem::path(TEST_FIXTURE_ROOT) /
                          L"cache" / L"b.gif";
    if (ohmymeme::prepare_copy_image(animated, 1, 2, root) != animated) {
        return 17;
    }

    const auto delta_root = std::filesystem::path(TEST_FIXTURE_ROOT) /
                            L"stg3-delta";
    for (int mode = 1; mode <= 6; ++mode) {
        const auto carrier = delta_root / (L"mode-" + std::to_wstring(mode) + L".gif");
        const auto expected = delta_root /
                              (L"mode-" + std::to_wstring(mode) +
                               L"-expected.png");
        const auto restored_delta = root /
                                     (L"delta-" + std::to_wstring(mode) + L".png");
        if (!ohmymeme::decode_stg3(carrier, restored_delta) ||
            read_pixels(restored_delta) != read_pixels(expected)) {
            return 20 + mode;
        }
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
