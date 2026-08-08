#include "ohmymeme/external_drag.h"

#include "ohmymeme/clipboard_output.h"
#include "ohmymeme/database.h"

#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>
#include <cwctype>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

std::string lower_ascii(std::wstring value) {
    for (auto& character : value) {
        character = static_cast<wchar_t>(std::towlower(character));
    }
    std::string result;
    result.reserve(value.size());
    for (const auto character : value) {
        result.push_back(character <= 0x7f ? static_cast<char>(character) : '?');
    }
    return result;
}

std::string executable_version(const std::filesystem::path& executable) {
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(executable.c_str(), &unused);
    if (size == 0) return {};
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(executable.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info),
                        &length) ||
        info == nullptr || length < sizeof(VS_FIXEDFILEINFO)) {
        return {};
    }
    std::ostringstream version;
    version << HIWORD(info->dwFileVersionMS) << '.'
            << LOWORD(info->dwFileVersionMS) << '.'
            << HIWORD(info->dwFileVersionLS) << '.'
            << LOWORD(info->dwFileVersionLS);
    return version.str();
}

struct StoredFormat {
    FORMATETC format{};
    STGMEDIUM medium{};
};

bool same_format(const FORMATETC& left, const FORMATETC& right) {
    return left.cfFormat == right.cfFormat &&
           left.dwAspect == right.dwAspect && left.lindex == right.lindex &&
           (left.tymed & right.tymed) != 0;
}

HRESULT duplicate_hglobal(const FORMATETC& format, const STGMEDIUM& source,
                          STGMEDIUM* destination) {
    if (destination == nullptr) {
        return E_POINTER;
    }
    if (source.tymed != TYMED_HGLOBAL || source.hGlobal == nullptr) {
        return DV_E_TYMED;
    }
    const auto copy = static_cast<HGLOBAL>(
        OleDuplicateData(source.hGlobal, format.cfFormat, 0));
    if (copy == nullptr) {
        return E_OUTOFMEMORY;
    }
    destination->tymed = TYMED_HGLOBAL;
    destination->hGlobal = copy;
    destination->pUnkForRelease = nullptr;
    return S_OK;
}

std::vector<unsigned char> hdrop_bytes(const std::filesystem::path& path) {
    const auto absolute = std::filesystem::absolute(path).wstring();
    std::vector<unsigned char> bytes(
        sizeof(DROPFILES) + (absolute.size() + 2) * sizeof(wchar_t), 0);
    auto* drop = reinterpret_cast<DROPFILES*>(bytes.data());
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    std::memcpy(bytes.data() + sizeof(DROPFILES), absolute.c_str(),
                (absolute.size() + 1) * sizeof(wchar_t));
    return bytes;
}

class FileDataObject final : public IDataObject {
public:
    explicit FileDataObject(std::filesystem::path path) : bytes_(hdrop_bytes(path)) {
        FORMATETC format{
            static_cast<CLIPFORMAT>(
                RegisterClipboardFormatW(L"QQ_Unicode_RichEdit_Format")),
            nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        const auto bytes = build_qq_rich_edit_format_bytes(path);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
        if (memory == nullptr) {
            throw std::runtime_error("failed to allocate QQ drag format");
        }
        void* destination = GlobalLock(memory);
        if (destination == nullptr) {
            GlobalFree(memory);
            throw std::runtime_error("failed to lock QQ drag format");
        }
        std::memcpy(destination, bytes.data(), bytes.size());
        GlobalUnlock(memory);
        StoredFormat stored;
        stored.format = format;
        stored.medium.tymed = TYMED_HGLOBAL;
        stored.medium.hGlobal = memory;
        stored.medium.pUnkForRelease = nullptr;
        stored_formats_.push_back(stored);
    }

    ~FileDataObject() {
        for (auto& stored : stored_formats_) {
            ReleaseStgMedium(&stored.medium);
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** value) override {
        if (value == nullptr) {
            return E_POINTER;
        }
        if (id == IID_IUnknown || id == IID_IDataObject) {
            *value = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *value = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format,
                                      STGMEDIUM* medium) override {
        if (format == nullptr || medium == nullptr) {
            return E_POINTER;
        }
        for (const auto& stored : stored_formats_) {
            if (same_format(stored.format, *format)) {
                return duplicate_hglobal(stored.format, stored.medium, medium);
            }
        }
        if (format->cfFormat != CF_HDROP) {
            return DV_E_FORMATETC;
        }
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes_.size());
        if (memory == nullptr) {
            return E_OUTOFMEMORY;
        }
        void* destination = GlobalLock(memory);
        if (destination == nullptr) {
            GlobalFree(memory);
            return E_OUTOFMEMORY;
        }
        std::memcpy(destination, bytes_.data(), bytes_.size());
        GlobalUnlock(memory);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = memory;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override {
        return DATA_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (format == nullptr) {
            return E_POINTER;
        }
        if (format->cfFormat == CF_HDROP &&
            (format->tymed & TYMED_HGLOBAL) != 0 &&
            format->dwAspect == DVASPECT_CONTENT) {
            return S_OK;
        }
        for (const auto& stored : stored_formats_) {
            if (same_format(stored.format, *format)) {
                return S_OK;
            }
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*,
                                                     FORMATETC* output) override {
        if (output != nullptr) {
            output->ptd = nullptr;
        }
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* format, STGMEDIUM* medium,
                                      BOOL release) override {
        if (format == nullptr || medium == nullptr) {
            return E_POINTER;
        }
        if (medium->tymed != TYMED_HGLOBAL || medium->hGlobal == nullptr ||
            (format->tymed & TYMED_HGLOBAL) == 0) {
            return DV_E_TYMED;
        }
        StoredFormat stored;
        stored.format = *format;
        stored.format.ptd = nullptr;
        stored.format.tymed = TYMED_HGLOBAL;
        if (release) {
            stored.medium = *medium;
            medium->tymed = TYMED_NULL;
            medium->hGlobal = nullptr;
            medium->pUnkForRelease = nullptr;
        } else {
            const auto copied =
                duplicate_hglobal(stored.format, *medium, &stored.medium);
            if (FAILED(copied)) {
                return copied;
            }
        }
        const auto existing = std::find_if(
            stored_formats_.begin(), stored_formats_.end(),
            [&](const auto& item) { return same_format(item.format, *format); });
        if (existing != stored_formats_.end()) {
            ReleaseStgMedium(&existing->medium);
            *existing = stored;
        } else {
            stored_formats_.push_back(stored);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction,
                                             IEnumFORMATETC** output) override {
        if (output == nullptr) {
            return E_POINTER;
        }
        if (direction != DATADIR_GET) {
            *output = nullptr;
            return E_NOTIMPL;
        }
        std::vector<FORMATETC> formats;
        formats.push_back(
            {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        for (const auto& stored : stored_formats_) {
            formats.push_back(stored.format);
        }
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(formats.size()),
                                     formats.data(), output);
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*,
                                      DWORD*) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }

private:
    std::atomic<ULONG> references_{1};
    std::vector<unsigned char> bytes_;
    std::vector<StoredFormat> stored_formats_;
};

HBITMAP create_drag_bitmap(const std::filesystem::path& path, SIZE* size) {
    if (size == nullptr) {
        return nullptr;
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        return nullptr;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
            &decoder))) {
        return nullptr;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return nullptr;
    }
    UINT source_width = 0;
    UINT source_height = 0;
    if (FAILED(frame->GetSize(&source_width, &source_height)) ||
        source_width == 0 || source_height == 0) {
        return nullptr;
    }
    constexpr UINT maximum = 96;
    const double scale =
        (std::min)(1.0,
                   (std::min)(static_cast<double>(maximum) / source_width,
                              static_cast<double>(maximum) / source_height));
    const auto width =
        std::max<UINT>(1, static_cast<UINT>(source_width * scale + 0.5));
    const auto height =
        std::max<UINT>(1, static_cast<UINT>(source_height * scale + 0.5));

    ComPtr<IWICBitmapScaler> scaler;
    IWICBitmapSource* source = frame.Get();
    if (width != source_width || height != source_height) {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), width, height,
                                      WICBitmapInterpolationModeFant))) {
            return nullptr;
        }
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    BITMAPINFO bitmap_info{};
    bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_info.bmiHeader.biWidth = static_cast<LONG>(width);
    bitmap_info.bmiHeader.biHeight = -static_cast<LONG>(height);
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    bitmap_info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &bitmap_info, DIB_RGB_COLORS,
                                      &pixels, nullptr, 0);
    if (bitmap == nullptr || pixels == nullptr) {
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
        }
        return nullptr;
    }
    const UINT stride = width * 4;
    if (FAILED(converter->CopyPixels(nullptr, stride, stride * height,
                                     static_cast<BYTE*>(pixels)))) {
        DeleteObject(bitmap);
        return nullptr;
    }
    size->cx = static_cast<LONG>(width);
    size->cy = static_cast<LONG>(height);
    return bitmap;
}

HBITMAP initialize_drag_image(const std::filesystem::path& path,
                              IDataObject* data_object) {
    SIZE size{};
    HBITMAP bitmap = create_drag_bitmap(path, &size);
    if (bitmap == nullptr) {
        return nullptr;
    }
    ComPtr<IDragSourceHelper> helper;
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&helper)))) {
        DeleteObject(bitmap);
        return nullptr;
    }
    SHDRAGIMAGE drag_image{};
    drag_image.sizeDragImage = size;
    drag_image.ptOffset.x = size.cx / 2;
    drag_image.ptOffset.y = size.cy / 2;
    drag_image.hbmpDragImage = bitmap;
    drag_image.crColorKey = CLR_NONE;
    if (FAILED(helper->InitializeFromBitmap(&drag_image, data_object))) {
        DeleteObject(bitmap);
        return nullptr;
    }
    return bitmap;
}

class FileDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** value) override {
        if (value == nullptr) {
            return E_POINTER;
        }
        if (id == IID_IUnknown || id == IID_IDropSource) {
            *value = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *value = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape,
                                                 DWORD key_state) override {
        if (escape) {
            return DRAGDROP_S_CANCEL;
        }
        if ((key_state & MK_LBUTTON) == 0) {
            POINT point{};
            if (GetCursorPos(&point)) {
                release_window_ = GetAncestor(WindowFromPoint(point), GA_ROOT);
            }
            return DRAGDROP_S_DROP;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override {
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }

    HWND release_window() const { return release_window_; }

private:
    std::atomic<ULONG> references_{1};
    HWND release_window_ = nullptr;
};

}  // namespace

void bind_external_drag_api(BridgeDispatcher& bridge, Database& database,
                            const std::filesystem::path& cache_directory,
                            const ExternalDragCallbacks& callbacks) {
    bridge.bind("begin_external_drag",
                [&database, cache_directory, callbacks](const auto& args) {
        if (!args.is_array() || args.size() != 1 ||
            !args.at(0).is_number_integer()) {
            throw std::invalid_argument(
                "begin_external_drag has invalid arguments");
        }
        const auto id = args.at(0).get<long long>();
        const auto row = database.get_by_id(id);
        if (row.is_null()) {
            return BridgeDispatcher::Json{{"ok", false},
                                          {"dropped", false},
                                          {"error", "meme_not_found"}};
        }
        const auto path =
            cache_directory / row.at("filename").get<std::string>();
        if (!std::filesystem::is_regular_file(path)) {
            return BridgeDispatcher::Json{{"ok", false},
                                          {"dropped", false},
                                          {"error", "file_not_found"}};
        }
        struct SourceDropRestore {
            const ExternalDragCallbacks& callbacks;
            ~SourceDropRestore() {
                if (callbacks.set_source_drop_enabled) {
                    callbacks.set_source_drop_enabled(true);
                }
            }
        } restore{callbacks};
        if (callbacks.set_source_drop_enabled) {
            callbacks.set_source_drop_enabled(false);
        }
        const auto result = callbacks.start
                                ? callbacks.start(path)
                                : ExternalDragResult{false, false,
                                                     "drag_unavailable"};
        if (result.dropped) {
            database.record_use(id);
            if (callbacks.hide) {
                callbacks.hide();
            }
        }
        BridgeDispatcher::Json response{{"ok", result.ok},
                                        {"dropped", result.dropped},
                                        {"target", result.target},
                                        {"delivery", result.delivery}};
        if (!result.error.empty()) {
            response["error"] = result.error;
        }
        return response;
    });
}

ExternalDragResult start_file_drag(const std::filesystem::path& path) {
    return send_fallback(path);
}

ExternalTargetProbe probe_target(std::uintptr_t native_window) {
    ExternalTargetProbe probe;
    HWND window = reinterpret_cast<HWND>(native_window);
    if (window == nullptr || !IsWindow(window)) return probe;
    if (const auto root = GetAncestor(window, GA_ROOT); root != nullptr) {
        window = root;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id == 0) return probe;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 process_id);
    if (process == nullptr) return probe;
    std::wstring executable(32768, L'\0');
    DWORD length = static_cast<DWORD>(executable.size());
    if (QueryFullProcessImageNameW(process, 0, executable.data(), &length)) {
        executable.resize(length);
        probe.executable = executable;
        probe.target = classify_external_target(probe.executable);
        probe.version = executable_version(probe.executable);
        probe.window_valid = true;
    }
    CloseHandle(process);
    return probe;
}

bool can_send_native_sticker(const ExternalTargetProbe&) { return false; }

ExternalDragResult send_native_sticker(
    const std::filesystem::path&, const ExternalTargetProbe& target) {
    return {false, false, "native_sticker_unverified", target.target,
            "fallback_image"};
}

ExternalDragResult send_fallback(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) {
        return {false, false, "file_not_found", "unknown", "fallback_image"};
    }
    const HRESULT initialized = OleInitialize(nullptr);
    if (FAILED(initialized)) {
        return {false, false, "ole_initialization_failed", "unknown",
                "fallback_image"};
    }
    auto* data = new FileDataObject(path);
    auto* source = new FileDropSource();
    const HBITMAP drag_bitmap = initialize_drag_image(path, data);
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT result =
        DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    const auto target = probe_target(
        reinterpret_cast<std::uintptr_t>(source->release_window()));
    if (drag_bitmap != nullptr) {
        DeleteObject(drag_bitmap);
    }
    data->Release();
    source->Release();
    OleUninitialize();
    if (result == DRAGDROP_S_DROP && (effect & DROPEFFECT_COPY) != 0) {
        return {true, true, {}, target.target, "fallback_image"};
    }
    if (result == DRAGDROP_S_CANCEL) {
        return {true, false, {}, target.target, "fallback_image"};
    }
    return {false, false, "drag_failed", target.target, "fallback_image"};
}

std::string classify_external_target(const std::filesystem::path& executable) {
    const auto value = lower_ascii(executable.filename().wstring());
    if (value == "qq.exe" || value == "qqnt.exe") {
        return "qq";
    }
    if (value == "wechat.exe" || value == "weixin.exe") {
        return "wechat";
    }
    return "unknown";
}

}  // namespace ohmymeme
