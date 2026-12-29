#include "ohmymeme/suggestion_window.h"

#include <dwmapi.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl.h>

#include <algorithm>
#include <utility>

namespace ohmymeme {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kSuggestionWindowClass[] =
    L"OhMyMemeNativeSuggestionWindow";
constexpr int kLogicalPadding = 8;
constexpr int kLogicalItemSize = 64;
constexpr int kLogicalGap = 8;
constexpr int kLogicalMoreWidth = 32;
constexpr int kLogicalHeight = 80;
constexpr int kLogicalPlacementGap = 4;
constexpr int kLogicalDragThreshold = 6;
constexpr std::size_t kVisibleItemCount = 6;
constexpr std::size_t kMaximumItemCount = 18;

int scale(int value, unsigned dpi) {
    return MulDiv(value, static_cast<int>(dpi == 0 ? 96 : dpi), 96);
}

int window_width(std::size_t item_count, unsigned dpi) {
    const auto count = static_cast<int>((std::min)(item_count, kVisibleItemCount));
    return scale(kLogicalPadding * 2 + kLogicalItemSize * count +
                     kLogicalGap * (count - 1) + kLogicalGap +
                     kLogicalMoreWidth,
                 dpi);
}

int item_step(unsigned dpi) {
    return scale(kLogicalItemSize + kLogicalGap, dpi);
}

long candidate_view_right(std::size_t item_count, unsigned dpi) {
    return window_width(item_count, dpi) - scale(kLogicalPadding, dpi) -
           scale(kLogicalMoreWidth, dpi);
}

bool arrow_at_point(const SuggestionPoint& point, std::size_t item_count,
                    unsigned dpi) {
    return item_count > kVisibleItemCount && point.x >= 0 && point.y >= 0 &&
           point.y < scale(kLogicalHeight, dpi) &&
           point.x >= candidate_view_right(item_count, dpi) &&
           point.x < window_width(item_count, dpi);
}

struct NativeBitmap {
    HBITMAP handle = nullptr;
    int width = 0;
    int height = 0;
};

NativeBitmap load_bitmap(const std::filesystem::path& path, int maximum_size) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width = 0;
    UINT height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
            &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0) {
        return {};
    }

    const double ratio = (std::min)(
        1.0, static_cast<double>(maximum_size) /
                 static_cast<double>((std::max)(width, height)));
    const UINT target_width =
        (std::max)(1U, static_cast<UINT>(static_cast<double>(width) * ratio));
    const UINT target_height =
        (std::max)(1U, static_cast<UINT>(static_cast<double>(height) * ratio));

    ComPtr<IWICBitmapSource> source = frame;
    ComPtr<IWICBitmapScaler> scaler;
    if (target_width != width || target_height != height) {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), target_width, target_height,
                                      WICBitmapInterpolationModeFant))) {
            return {};
        }
        source = scaler;
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return {};
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(target_width);
    info.bmiHeader.biHeight = -static_cast<LONG>(target_height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels,
                                      nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (bitmap == nullptr || pixels == nullptr ||
        FAILED(converter->CopyPixels(nullptr, target_width * 4,
                                     target_width * target_height * 4,
                                     static_cast<BYTE*>(pixels)))) {
        if (bitmap != nullptr) {
            DeleteObject(bitmap);
        }
        return {};
    }
    return {bitmap, static_cast<int>(target_width),
            static_cast<int>(target_height)};
}

bool apps_use_light_theme() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const auto status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return status != ERROR_SUCCESS || value != 0;
}

}  // namespace

std::optional<SuggestionPlacement> suggestion_window_placement(
    const InputRect& input, const InputRect& work_area, std::size_t item_count,
    unsigned dpi) {
    if (item_count == 0 || input.right <= input.left ||
        input.bottom <= input.top || work_area.right <= work_area.left ||
        work_area.bottom <= work_area.top) {
        return std::nullopt;
    }
    const long width = window_width(item_count, dpi);
    const long height = scale(kLogicalHeight, dpi);
    const long gap = scale(kLogicalPlacementGap, dpi);
    long left = input.left;
    left = (std::max)(work_area.left,
                      (std::min)(left, work_area.right - width));

    const bool above = input.top - gap - height >= work_area.top;
    long top = above ? input.top - gap - height : input.bottom + gap;
    top = (std::max)(work_area.top,
                     (std::min)(top, work_area.bottom - height));
    return SuggestionPlacement{{left, top, left + width, top + height}, above};
}

std::optional<std::size_t> suggestion_item_at_point(
    const SuggestionPoint& point, std::size_t item_count, unsigned dpi,
    long scroll_offset) {
    if (item_count == 0 || point.x < 0 || point.y < 0 ||
        point.y >= scale(kLogicalHeight, dpi) ||
        point.x >= candidate_view_right(item_count, dpi)) {
        return std::nullopt;
    }
    const long padding = scale(kLogicalPadding, dpi);
    const long item = scale(kLogicalItemSize, dpi);
    const long gap = scale(kLogicalGap, dpi);
    if (point.x < padding || point.y < padding ||
        point.y >= padding + item) {
        return std::nullopt;
    }
    const long content_x = point.x + suggestion_clamp_scroll_offset(
                                         scroll_offset, item_count, dpi);
    for (std::size_t index = 0; index < item_count; ++index) {
        const long left = padding + static_cast<long>(index) * (item + gap);
        if (content_x >= left && content_x < left + item) {
            return index;
        }
    }
    return std::nullopt;
}

long suggestion_max_scroll_offset(std::size_t item_count, unsigned dpi) {
    if (item_count <= kVisibleItemCount) {
        return 0;
    }
    return static_cast<long>(item_count - kVisibleItemCount) * item_step(dpi);
}

long suggestion_clamp_scroll_offset(long offset, std::size_t item_count,
                                     unsigned dpi) {
    return (std::max)(0L, (std::min)(offset,
                                    suggestion_max_scroll_offset(item_count,
                                                                 dpi)));
}

bool suggestion_drag_started(const SuggestionPoint& origin,
                             const SuggestionPoint& current, unsigned dpi) {
    const long threshold = scale(kLogicalDragThreshold, dpi);
    return std::abs(current.x - origin.x) >= threshold ||
           std::abs(current.y - origin.y) >= threshold;
}

DWORD suggestion_window_extended_style() {
    return WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
}

LRESULT suggestion_window_mouse_activate_result() { return MA_NOACTIVATE; }

SuggestionPalette suggestion_palette(bool light_theme) {
    if (light_theme) {
        return {RGB(255, 255, 255), RGB(241, 243, 247), RGB(44, 49, 58),
                RGB(190, 194, 202)};
    }
    return {RGB(32, 33, 36), RGB(48, 49, 54), RGB(235, 238, 243),
            RGB(105, 108, 116)};
}

bool suggestion_theme_refresh_message(UINT message) {
    return message == WM_SETTINGCHANGE || message == WM_THEMECHANGED;
}

bool suggestion_back_buffer_needs_resize(
    const SuggestionBackBufferSize& current,
    const SuggestionBackBufferSize& requested) {
    return requested.width <= 0 || requested.height <= 0 ||
           current.width != requested.width ||
           current.height != requested.height;
}

struct SuggestionWindow::State {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    ClickCallback on_click;
    std::vector<SuggestionWindowItem> items;
    std::vector<NativeBitmap> bitmaps;
    std::string target_key;
    unsigned dpi = 96;
    long scroll_offset = 0;
    long drag_origin_offset = 0;
    SuggestionPoint drag_origin;
    bool mouse_captured = false;
    bool dragging = false;
    bool light_theme = true;
    HDC back_dc = nullptr;
    HBITMAP back_bitmap = nullptr;
    HGDIOBJ back_previous = nullptr;
    SuggestionBackBufferSize back_size;

    ~State() {
        clear_back_buffer();
        clear_bitmaps();
        if (window != nullptr) {
            DestroyWindow(window);
        }
    }

    void clear_bitmaps() {
        for (const auto& bitmap : bitmaps) {
            if (bitmap.handle != nullptr) {
                DeleteObject(bitmap.handle);
            }
        }
        bitmaps.clear();
    }

    void clear_back_buffer() {
        if (back_dc != nullptr && back_previous != nullptr) {
            SelectObject(back_dc, back_previous);
        }
        back_previous = nullptr;
        if (back_bitmap != nullptr) {
            DeleteObject(back_bitmap);
        }
        back_bitmap = nullptr;
        if (back_dc != nullptr) {
            DeleteDC(back_dc);
        }
        back_dc = nullptr;
        back_size = {};
    }

    bool ensure_back_buffer(HDC reference, const RECT& client) {
        const SuggestionBackBufferSize requested{client.right - client.left,
                                                 client.bottom - client.top};
        if (requested.width <= 0 || requested.height <= 0) return false;
        if (!suggestion_back_buffer_needs_resize(back_size, requested) &&
            back_dc != nullptr && back_bitmap != nullptr) {
            return true;
        }
        clear_back_buffer();
        back_dc = CreateCompatibleDC(reference);
        back_bitmap = CreateCompatibleBitmap(reference, requested.width,
                                             requested.height);
        if (back_dc == nullptr || back_bitmap == nullptr) {
            clear_back_buffer();
            return false;
        }
        back_previous = SelectObject(back_dc, back_bitmap);
        if (back_previous == nullptr || back_previous == HGDI_ERROR) {
            back_previous = nullptr;
            clear_back_buffer();
            return false;
        }
        back_size = requested;
        return true;
    }

    void refresh_theme() {
        const bool next = apps_use_light_theme();
        if (next == light_theme) return;
        light_theme = next;
        if (window != nullptr) InvalidateRect(window, nullptr, FALSE);
    }

    void draw(HDC dc, const RECT& client) const {
        const auto palette = suggestion_palette(light_theme);
        HBRUSH background = CreateSolidBrush(palette.background);
        FillRect(dc, &client, background);
        DeleteObject(background);

        const int padding = scale(kLogicalPadding, dpi);
        const int item = scale(kLogicalItemSize, dpi);
        const int gap = scale(kLogicalGap, dpi);
        HBRUSH tile = CreateSolidBrush(palette.tile);
        HDC image_dc = CreateCompatibleDC(dc);
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, 0, 0,
                          static_cast<int>(candidate_view_right(items.size(),
                                                                dpi)),
                          client.bottom);
        for (std::size_t index = 0; index < items.size(); ++index) {
            const int left = padding + static_cast<int>(index) * (item + gap) -
                             static_cast<int>(scroll_offset);
            if (left + item <= padding ||
                left >= candidate_view_right(items.size(), dpi)) {
                continue;
            }
            RECT bounds{left, padding, left + item, padding + item};
            FillRect(dc, &bounds, tile);
            if (image_dc == nullptr || index >= bitmaps.size() ||
                bitmaps[index].handle == nullptr) {
                continue;
            }
            const auto& bitmap = bitmaps[index];
            const auto previous = SelectObject(image_dc, bitmap.handle);
            const int x = left + (item - bitmap.width) / 2;
            const int y = padding + (item - bitmap.height) / 2;
            BitBlt(dc, x, y, bitmap.width, bitmap.height, image_dc, 0, 0,
                   SRCCOPY);
            SelectObject(image_dc, previous);
        }
        if (saved != 0) RestoreDC(dc, saved);
        if (image_dc != nullptr) DeleteDC(image_dc);
        DeleteObject(tile);

        const int more_left =
            static_cast<int>(candidate_view_right(items.size(), dpi));
        const bool has_more =
            scroll_offset < suggestion_max_scroll_offset(items.size(), dpi);
        HPEN arrow_pen = CreatePen(PS_SOLID, scale(2, dpi),
                                   has_more ? palette.arrow
                                            : palette.arrow_disabled);
        const auto previous_pen = SelectObject(dc, arrow_pen);
        const int center_y = client.bottom / 2;
        const int center_x = more_left + scale(kLogicalMoreWidth / 2, dpi);
        MoveToEx(dc, center_x - scale(3, dpi), center_y - scale(7, dpi),
                 nullptr);
        LineTo(dc, center_x + scale(3, dpi), center_y);
        LineTo(dc, center_x - scale(3, dpi), center_y + scale(7, dpi));
        SelectObject(dc, previous_pen);
        DeleteObject(arrow_pen);
    }

    void paint() {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        if (dc == nullptr) return;
        RECT client{};
        GetClientRect(window, &client);
        if (ensure_back_buffer(dc, client)) {
            draw(back_dc, client);
            BitBlt(dc, 0, 0, client.right - client.left,
                   client.bottom - client.top, back_dc, 0, 0, SRCCOPY);
        } else {
            draw(dc, client);
        }
        EndPaint(window, &paint);
    }

    void set_scroll_offset(long offset) {
        const long clamped = suggestion_clamp_scroll_offset(
            offset, items.size(), dpi);
        if (clamped != scroll_offset) {
            scroll_offset = clamped;
            InvalidateRect(window, nullptr, FALSE);
        }
    }

    LRESULT message(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_MOUSEACTIVATE) {
            return suggestion_window_mouse_activate_result();
        }
        if (suggestion_theme_refresh_message(message)) {
            refresh_theme();
            return 0;
        }
        if (message == WM_SIZE) {
            clear_back_buffer();
            return 0;
        }
        if (message == WM_DPICHANGED) {
            dpi = HIWORD(wparam);
            clear_back_buffer();
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (message == WM_LBUTTONDOWN) {
            drag_origin = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            drag_origin_offset = scroll_offset;
            dragging = false;
            SetCapture(window);
            mouse_captured = GetCapture() == window;
            return 0;
        }
        if (message == WM_MOUSEMOVE && mouse_captured &&
            (wparam & MK_LBUTTON) != 0) {
            const SuggestionPoint current{GET_X_LPARAM(lparam),
                                          GET_Y_LPARAM(lparam)};
            if (!dragging && suggestion_drag_started(drag_origin, current, dpi)) {
                dragging = true;
            }
            if (dragging) {
                set_scroll_offset(drag_origin_offset -
                                  (current.x - drag_origin.x));
            }
            return 0;
        }
        if (message == WM_LBUTTONUP) {
            const SuggestionPoint point{GET_X_LPARAM(lparam),
                                        GET_Y_LPARAM(lparam)};
            const bool was_dragging = dragging;
            if (mouse_captured) {
                ReleaseCapture();
            }
            mouse_captured = false;
            if (!was_dragging && arrow_at_point(point, items.size(), dpi)) {
                set_scroll_offset(scroll_offset +
                                  static_cast<long>(kVisibleItemCount) *
                                      item_step(dpi));
            } else if (!was_dragging) {
                const auto index = suggestion_item_at_point(
                    point, items.size(), dpi, scroll_offset);
                if (index && *index < items.size() && !target_key.empty() &&
                    on_click) {
                    on_click({items[*index].meme_id, target_key});
                }
            }
            dragging = false;
            return 0;
        }
        if (message == WM_CAPTURECHANGED) {
            mouse_captured = false;
            dragging = false;
            return 0;
        }
        if (message == WM_MOUSEWHEEL) {
            const int detents = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
            if (detents != 0) {
                set_scroll_offset(scroll_offset -
                                  static_cast<long>(detents) * item_step(dpi));
            }
            return 0;
        }
        if (message == WM_PAINT) {
            paint();
            return 0;
        }
        if (message == WM_ERASEBKGND) {
            return 1;
        }
        if (message == WM_NCHITTEST) {
            return HTCLIENT;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT message,
                                        WPARAM wparam, LPARAM lparam) {
        State* state = reinterpret_cast<State*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            state = static_cast<State*>(create->lpCreateParams);
            state->window = window;
            SetWindowLongPtrW(window, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(state));
        }
        return state != nullptr
                   ? state->message(message, wparam, lparam)
                   : DefWindowProcW(window, message, wparam, lparam);
    }
};

SuggestionWindow::SuggestionWindow(HINSTANCE instance, ClickCallback on_click)
    : state_(std::make_unique<State>()) {
    state_->instance = instance;
    state_->on_click = std::move(on_click);
}

SuggestionWindow::~SuggestionWindow() = default;

bool SuggestionWindow::create() {
    if (state_->window != nullptr) {
        return true;
    }
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    window_class.lpfnWndProc = State::window_proc;
    window_class.hInstance = state_->instance;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32649));
    window_class.lpszClassName = kSuggestionWindowClass;
    if (GetClassInfoExW(state_->instance, kSuggestionWindowClass,
                        &window_class) == FALSE &&
        RegisterClassExW(&window_class) == 0) {
        return false;
    }
    state_->window = CreateWindowExW(
        suggestion_window_extended_style(), kSuggestionWindowClass, L"",
        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, state_->instance, state_.get());
    if (state_->window == nullptr) {
        return false;
    }
    state_->light_theme = apps_use_light_theme();
    const DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_ROUND;
    DwmSetWindowAttribute(state_->window, DWMWA_WINDOW_CORNER_PREFERENCE,
                          &preference, sizeof(preference));
    return true;
}

bool SuggestionWindow::show(const std::vector<SuggestionWindowItem>& items,
                            const InputRect& input,
                            const std::string& target_key) {
    if (items.empty() || target_key.empty() || !create()) {
        hide();
        return false;
    }
    state_->items.assign(
        items.begin(),
        items.begin() + (std::min)(items.size(), kMaximumItemCount));
    state_->target_key = target_key;
    state_->scroll_offset = 0;
    state_->drag_origin_offset = 0;
    state_->mouse_captured = false;
    state_->dragging = false;
    state_->refresh_theme();

    RECT input_rect{input.left, input.top, input.right, input.bottom};
    const HMONITOR monitor =
        MonitorFromRect(&input_rect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(monitor, &info) == FALSE) {
        hide();
        return false;
    }
    state_->dpi = GetDpiForWindow(state_->window);
    if (state_->dpi == 0) {
        state_->dpi = 96;
    }
    const InputRect work_area{info.rcWork.left, info.rcWork.top,
                              info.rcWork.right, info.rcWork.bottom};
    const auto placement = suggestion_window_placement(
        input, work_area, state_->items.size(), state_->dpi);
    if (!placement) {
        hide();
        return false;
    }

    state_->clear_bitmaps();
    const int image_size = scale(kLogicalItemSize - 8, state_->dpi);
    for (const auto& item : state_->items) {
        state_->bitmaps.push_back(load_bitmap(item.image_path, image_size));
    }

    const int radius = scale(12, state_->dpi);
    HRGN region = CreateRoundRectRgn(
        0, 0, placement->rect.width() + 1, placement->rect.height() + 1,
        radius, radius);
    if (region != nullptr && SetWindowRgn(state_->window, region, FALSE) == 0) {
        DeleteObject(region);
    }
    SetWindowPos(state_->window, HWND_TOPMOST, placement->rect.left,
                 placement->rect.top, placement->rect.width(),
                 placement->rect.height(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(state_->window, nullptr, FALSE);
    return true;
}

void SuggestionWindow::hide() {
    if (state_->window != nullptr) {
        ShowWindow(state_->window, SW_HIDE);
    }
    state_->items.clear();
    state_->target_key.clear();
    state_->scroll_offset = 0;
    state_->drag_origin_offset = 0;
    state_->mouse_captured = false;
    state_->dragging = false;
    state_->clear_bitmaps();
}

bool SuggestionWindow::visible() const {
    return state_->window != nullptr && IsWindowVisible(state_->window) != FALSE;
}

HWND SuggestionWindow::handle() const { return state_->window; }

}  // namespace ohmymeme
