#include "ohmymeme/thumbnail.h"

#include "ohmymeme/import_service.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl.h>

#include <algorithm>

namespace ohmymeme {

using Microsoft::WRL::ComPtr;

bool ensure_thumbnail(const std::filesystem::path& source,
                      const std::filesystem::path& destination,
                      int maximum_size) {
    const auto limit = (std::max)(1, maximum_size);
    const auto cached = probe_image(destination);
    if (cached.valid && cached.extension == ".png" &&
        cached.width <= limit && cached.height <= limit) {
        return true;
    }
    std::filesystem::create_directories(destination.parent_path());
    auto temporary = destination;
    temporary += L".tmp";
    std::error_code error;
    std::filesystem::remove(temporary, error);

    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    bool success = false;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> source_frame;
        UINT width = 0;
        UINT height = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(
                source.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &source_frame)) &&
            SUCCEEDED(source_frame->GetSize(&width, &height)) && width > 0 &&
            height > 0) {
            UINT target_width = width;
            UINT target_height = height;
            if (width > static_cast<UINT>(limit) ||
                height > static_cast<UINT>(limit)) {
                const double scale =
                    static_cast<double>(limit) /
                    static_cast<double>((std::max)(width, height));
                target_width =
                    (std::max)(1U, static_cast<UINT>(width * scale));
                target_height =
                    (std::max)(1U, static_cast<UINT>(height * scale));
            }
            ComPtr<IWICBitmapSource> bitmap_source;
            ComPtr<IWICBitmapScaler> scaler;
            if (target_width != width || target_height != height) {
                if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                    SUCCEEDED(scaler->Initialize(
                        source_frame.Get(), target_width, target_height,
                        WICBitmapInterpolationModeFant))) {
                    bitmap_source = scaler;
                }
            } else {
                bitmap_source = source_frame;
            }
            ComPtr<IWICFormatConverter> converter;
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> encoder;
            ComPtr<IWICBitmapFrameEncode> frame;
            IPropertyBag2* options = nullptr;
            WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
            if (bitmap_source &&
                SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(
                    bitmap_source.Get(), GUID_WICPixelFormat32bppBGRA,
                    WICBitmapDitherTypeNone, nullptr, 0.0,
                    WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(factory->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromFilename(temporary.c_str(),
                                                         GENERIC_WRITE)) &&
                SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng,
                                                 nullptr, &encoder)) &&
                SUCCEEDED(encoder->Initialize(stream.Get(),
                                              WICBitmapEncoderNoCache)) &&
                SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) &&
                SUCCEEDED(frame->Initialize(options)) &&
                SUCCEEDED(frame->SetSize(target_width, target_height)) &&
                SUCCEEDED(frame->SetPixelFormat(&format)) &&
                SUCCEEDED(frame->WriteSource(converter.Get(), nullptr)) &&
                SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
                success = true;
            }
            if (options != nullptr) {
                options->Release();
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    if (!success ||
        !MoveFileExW(temporary.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

}  // namespace ohmymeme
