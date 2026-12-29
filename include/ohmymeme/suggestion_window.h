#pragma once

#include "ohmymeme/input_context.h"

#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ohmymeme {

struct SuggestionPoint {
    long x = 0;
    long y = 0;
};

struct SuggestionRect {
    long left = 0;
    long top = 0;
    long right = 0;
    long bottom = 0;

    [[nodiscard]] long width() const { return right - left; }
    [[nodiscard]] long height() const { return bottom - top; }
};

struct SuggestionPlacement {
    SuggestionRect rect;
    bool above_input = true;
};

struct SuggestionWindowItem {
    long long meme_id = 0;
    std::filesystem::path image_path;
};

struct SuggestionClick {
    long long meme_id = 0;
    std::string target_key;
};

struct SuggestionPalette {
    COLORREF background = 0;
    COLORREF tile = 0;
    COLORREF arrow = 0;
    COLORREF arrow_disabled = 0;
};

struct SuggestionBackBufferSize {
    int width = 0;
    int height = 0;
};

[[nodiscard]] std::optional<SuggestionPlacement> suggestion_window_placement(
    const InputRect& input, const InputRect& work_area, std::size_t item_count,
    unsigned dpi);
[[nodiscard]] std::optional<std::size_t> suggestion_item_at_point(
    const SuggestionPoint& point, std::size_t item_count, unsigned dpi,
    long scroll_offset = 0);
[[nodiscard]] long suggestion_max_scroll_offset(std::size_t item_count,
                                                unsigned dpi);
[[nodiscard]] long suggestion_clamp_scroll_offset(long offset,
                                                  std::size_t item_count,
                                                  unsigned dpi);
[[nodiscard]] bool suggestion_drag_started(const SuggestionPoint& origin,
                                           const SuggestionPoint& current,
                                           unsigned dpi);
[[nodiscard]] DWORD suggestion_window_extended_style();
[[nodiscard]] LRESULT suggestion_window_mouse_activate_result();
[[nodiscard]] SuggestionPalette suggestion_palette(bool light_theme);
[[nodiscard]] bool suggestion_theme_refresh_message(UINT message);
[[nodiscard]] bool suggestion_back_buffer_needs_resize(
    const SuggestionBackBufferSize& current,
    const SuggestionBackBufferSize& requested);

class SuggestionWindow {
public:
    using ClickCallback = std::function<void(const SuggestionClick&)>;

    SuggestionWindow(HINSTANCE instance, ClickCallback on_click);
    ~SuggestionWindow();

    SuggestionWindow(const SuggestionWindow&) = delete;
    SuggestionWindow& operator=(const SuggestionWindow&) = delete;

    bool create();
    bool show(const std::vector<SuggestionWindowItem>& items,
              const InputRect& input, const std::string& target_key);
    void hide();
    [[nodiscard]] bool visible() const;
    [[nodiscard]] HWND handle() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace ohmymeme
