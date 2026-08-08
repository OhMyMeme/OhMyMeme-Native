#include "ohmymeme/clipboard_output.h"

#include "ohmymeme/database.h"
#include "ohmymeme/media_transform.h"
#include "ohmymeme/settings_api.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <stdexcept>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

std::vector<unsigned char> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to open clipboard image");
    }
    input.seekg(0, std::ios::end);
    const auto length = input.tellg();
    if (length <= 0) {
        throw std::runtime_error("clipboard image is empty");
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) {
        throw std::runtime_error("failed to read clipboard image");
    }
    return bytes;
}

std::wstring lower_extension(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t value) {
                       return static_cast<wchar_t>(std::towlower(value));
                   });
    return extension;
}

std::vector<unsigned char> build_hdrop(const std::filesystem::path& path) {
    const auto absolute = std::filesystem::absolute(path).wstring();
    const auto text_bytes = (absolute.size() + 2) * sizeof(wchar_t);
    std::vector<unsigned char> bytes(sizeof(DROPFILES) + text_bytes, 0);
    auto* drop = reinterpret_cast<DROPFILES*>(bytes.data());
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    std::memcpy(bytes.data() + sizeof(DROPFILES), absolute.c_str(),
                (absolute.size() + 1) * sizeof(wchar_t));
    return bytes;
}

std::string utf8_text(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        throw std::runtime_error("failed to encode clipboard path");
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, value.data(),
                            static_cast<int>(value.size()), text.data(), size,
                            nullptr, nullptr) != size) {
        throw std::runtime_error("failed to encode clipboard path");
    }
    return text;
}

std::string escape_xml(std::string value) {
    const std::pair<std::string, std::string> replacements[] = {
        {"&", "&amp;"}, {"\"", "&quot;"}, {"'", "&apos;"},
        {"<", "&lt;"},  {">", "&gt;"},
    };
    for (const auto& [source, replacement] : replacements) {
        std::size_t offset = 0;
        while ((offset = value.find(source, offset)) != std::string::npos) {
            value.replace(offset, source.size(), replacement);
            offset += replacement.size();
        }
    }
    return value;
}

ClipboardNamedFormat build_qq_rich_edit_format(
    const std::filesystem::path& path) {
    const auto absolute = std::filesystem::absolute(path).wstring();
    const auto filepath = escape_xml(utf8_text(absolute));
    const auto xml =
        "<QQRichEditFormat><Info version=\"1001\"></Info>"
        "<EditElement type=\"1\" filepath=\"" +
        filepath +
        "\" shortcut=\"\"></EditElement></QQRichEditFormat>";
    ClipboardNamedFormat format;
    format.name = L"QQ_Unicode_RichEdit_Format";
    format.bytes.assign(xml.begin(), xml.end());
    format.bytes.push_back(0);
    return format;
}

std::vector<unsigned char> decode_dib(const std::filesystem::path& path) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitialize = initialized == S_OK || initialized == S_FALSE;
    std::vector<unsigned char> dib;
    {
        ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) {
            if (uninitialize) {
                CoUninitialize();
            }
            return dib;
        }
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(factory->CreateDecoderFromFilename(
                path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnLoad, &decoder))) {
            if (uninitialize) {
                CoUninitialize();
            }
            return dib;
        }
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT width = 0;
        UINT height = 0;
        if (FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(frame->GetSize(&width, &height)) || width == 0 ||
            height == 0) {
            if (uninitialize) {
                CoUninitialize();
            }
            return dib;
        }
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(
                frame.Get(), GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0,
                WICBitmapPaletteTypeCustom))) {
            if (uninitialize) {
                CoUninitialize();
            }
            return dib;
        }
        const auto stride = static_cast<std::size_t>(width) * 4;
        const auto pixel_size = stride * height;
        dib.resize(sizeof(BITMAPINFOHEADER) + pixel_size);
        auto* header = reinterpret_cast<BITMAPINFOHEADER*>(dib.data());
        *header = {};
        header->biSize = sizeof(BITMAPINFOHEADER);
        header->biWidth = static_cast<LONG>(width);
        header->biHeight = static_cast<LONG>(height);
        header->biPlanes = 1;
        header->biBitCount = 32;
        header->biCompression = BI_RGB;
        header->biSizeImage = static_cast<DWORD>(pixel_size);

        std::vector<unsigned char> top_down(pixel_size);
        if (FAILED(converter->CopyPixels(
                nullptr, static_cast<UINT>(stride),
                static_cast<UINT>(top_down.size()), top_down.data()))) {
            dib.clear();
        } else {
            auto* pixels = dib.data() + sizeof(BITMAPINFOHEADER);
            for (UINT row = 0; row < height; ++row) {
                std::memcpy(pixels + static_cast<std::size_t>(row) * stride,
                            top_down.data() +
                                static_cast<std::size_t>(height - row - 1) *
                                    stride,
                            stride);
            }
        }
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return dib;
}

bool set_clipboard_bytes(UINT format,
                         const std::vector<unsigned char>& bytes) {
    if (bytes.empty()) {
        return true;
    }
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (memory == nullptr) {
        return false;
    }
    void* destination = GlobalLock(memory);
    if (destination == nullptr) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(destination, bytes.data(), bytes.size());
    GlobalUnlock(memory);
    if (SetClipboardData(format, memory) == nullptr) {
        GlobalFree(memory);
        return false;
    }
    return true;
}

void require_one_id(const BridgeDispatcher::Json& args) {
    if (!args.is_array() || args.size() != 1 ||
        !args.at(0).is_number_integer()) {
        throw std::invalid_argument("copy_meme has invalid arguments");
    }
}

}  // namespace

ClipboardPayload prepare_clipboard_payload(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("clipboard source does not exist");
    }
    ClipboardPayload payload;
    payload.dib = decode_dib(path);
    payload.hdrop = build_hdrop(path);
    payload.named_formats.push_back(build_qq_rich_edit_format(path));
    const auto extension = lower_extension(path);
    if (extension == L".png") {
        payload.custom_format = L"PNG";
    } else if (extension == L".gif") {
        payload.custom_format = L"GIF";
    } else if (extension == L".webp") {
        payload.custom_format = L"WebP";
    }
    if (!payload.custom_format.empty()) {
        payload.custom_bytes = read_file(path);
    }
    if (payload.dib.empty() && payload.custom_bytes.empty()) {
        throw std::runtime_error("unsupported clipboard image");
    }
    return payload;
}

std::vector<unsigned char> build_qq_rich_edit_format_bytes(
    const std::filesystem::path& path) {
    return build_qq_rich_edit_format(path).bytes;
}

bool write_clipboard_payload(const ClipboardPayload& payload,
                             std::uintptr_t owner) {
    if (!OpenClipboard(reinterpret_cast<HWND>(owner))) {
        return false;
    }
    bool success = EmptyClipboard() != FALSE;
    for (const auto& format : payload.named_formats) {
        if (!success) {
            break;
        }
        success = set_clipboard_bytes(
            RegisterClipboardFormatW(format.name.c_str()), format.bytes);
    }
    if (success) {
        success = set_clipboard_bytes(CF_DIB, payload.dib);
    }
    if (success) {
        success = set_clipboard_bytes(CF_HDROP, payload.hdrop);
    }
    if (success && !payload.custom_format.empty()) {
        success = set_clipboard_bytes(
            RegisterClipboardFormatW(payload.custom_format.c_str()),
            payload.custom_bytes);
    }
    CloseClipboard();
    return success;
}

void bind_clipboard_output_api(BridgeDispatcher& bridge, Database& database,
                               SettingsStore& settings,
                               const std::filesystem::path& cache_directory,
                               const ClipboardOutputCallbacks& callbacks) {
    bridge.bind("copy_meme", [&database, &settings, cache_directory, callbacks](
                                 const BridgeDispatcher::Json& args) {
        require_one_id(args);
        const auto id = args.at(0).get<long long>();
        const auto row = database.get_by_id(id);
        if (row.is_null()) {
            return BridgeDispatcher::Json(false);
        }
        const auto path =
            cache_directory / row.at("filename").get<std::string>();
        if (!std::filesystem::is_regular_file(path)) {
            return BridgeDispatcher::Json(false);
        }
        try {
            const auto config = settings.get();
            const auto prepared = prepare_copy_image(
                path, config.value("copy_resize_mode", 1),
                config.value("copy_resize_max", 200),
                std::filesystem::temp_directory_path());
            const auto payload = prepare_clipboard_payload(prepared);
            if (!callbacks.write || !callbacks.write(payload)) {
                return BridgeDispatcher::Json(false);
            }
            database.record_use(id);
            if (callbacks.hide) {
                callbacks.hide();
            }
            return BridgeDispatcher::Json(true);
        } catch (...) {
            return BridgeDispatcher::Json(false);
        }
    });
}

}  // namespace ohmymeme
