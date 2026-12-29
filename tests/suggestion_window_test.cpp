#include "ohmymeme/suggestion_window.h"

#include <windows.h>

#include <iostream>

int main() {
    const ohmymeme::InputRect work_area{0, 0, 1920, 1080};
    const auto above = ohmymeme::suggestion_window_placement(
        {700, 600, 1700, 680}, work_area, 18, 96);
    if (!above || !above->above_input || above->rect.bottom != 596 ||
        above->rect.left != 700 || above->rect.width() != 480 ||
        above->rect.right > work_area.right) {
        std::cerr << "above-input placement failed\n";
        return 1;
    }

    const auto below = ohmymeme::suggestion_window_placement(
        {50, 10, 550, 70}, work_area, 6, 96);
    if (!below || below->above_input || below->rect.top < 70) {
        std::cerr << "below-input fallback failed\n";
        return 2;
    }

    const auto edge = ohmymeme::suggestion_window_placement(
        {1850, 900, 1910, 970}, work_area, 6, 96);
    if (!edge || edge->rect.right > work_area.right ||
        edge->rect.left < work_area.left || edge->rect.bottom > work_area.bottom) {
        std::cerr << "screen-edge clamping failed\n";
        return 3;
    }

    const auto dpi_96 = ohmymeme::suggestion_window_placement(
        {400, 500, 900, 580}, work_area, 6, 96);
    const auto dpi_144 = ohmymeme::suggestion_window_placement(
        {400, 700, 1150, 820}, {0, 0, 2880, 1620}, 6, 144);
    if (!dpi_96 || !dpi_144 ||
        dpi_144->rect.width() * 2 != dpi_96->rect.width() * 3 ||
        dpi_144->rect.height() * 2 != dpi_96->rect.height() * 3) {
        std::cerr << "high-DPI scaling failed\n";
        return 4;
    }

    if (ohmymeme::suggestion_window_placement(
            {100, 100, 500, 180}, work_area, 0, 96)) {
        std::cerr << "empty results produced a window\n";
        return 5;
    }

    const auto style = ohmymeme::suggestion_window_extended_style();
    if ((style & WS_EX_TOOLWINDOW) == 0 || (style & WS_EX_NOACTIVATE) == 0 ||
        (style & WS_EX_TOPMOST) == 0 ||
        ohmymeme::suggestion_window_mouse_activate_result() != MA_NOACTIVATE) {
        std::cerr << "no-activate window contract failed\n";
        return 6;
    }

    if (ohmymeme::suggestion_item_at_point({12, 12}, 6, 96) != 0 ||
        ohmymeme::suggestion_item_at_point({-1, 12}, 6, 96) ||
        ohmymeme::suggestion_item_at_point({470, 12}, 6, 96) ||
        ohmymeme::suggestion_item_at_point({12, 90}, 6, 96)) {
        std::cerr << "candidate hit testing failed\n";
        return 7;
    }

    const auto max_offset =
        ohmymeme::suggestion_max_scroll_offset(18, 96);
    if (max_offset != 864 ||
        ohmymeme::suggestion_clamp_scroll_offset(-20, 18, 96) != 0 ||
        ohmymeme::suggestion_clamp_scroll_offset(900, 18, 96) != max_offset ||
        ohmymeme::suggestion_item_at_point({12, 12}, 18, 96, 72) != 1 ||
        ohmymeme::suggestion_item_at_point({460, 12}, 18, 96, 0)) {
        std::cerr << "candidate scrolling contract failed\n";
        return 8;
    }

    if (ohmymeme::suggestion_drag_started({100, 20}, {105, 25}, 96) ||
        !ohmymeme::suggestion_drag_started({100, 20}, {106, 20}, 96) ||
        !ohmymeme::suggestion_drag_started({100, 20}, {100, 26}, 96)) {
        std::cerr << "drag threshold contract failed\n";
        return 9;
    }

    const auto light = ohmymeme::suggestion_palette(true);
    const auto dark = ohmymeme::suggestion_palette(false);
    if (light.background != RGB(255, 255, 255) ||
        light.tile != RGB(241, 243, 247) ||
        light.arrow != RGB(44, 49, 58) ||
        light.arrow_disabled != RGB(190, 194, 202) ||
        dark.background != RGB(32, 33, 36) ||
        dark.tile != RGB(48, 49, 54) ||
        dark.arrow != RGB(235, 238, 243) ||
        dark.arrow_disabled != RGB(105, 108, 116)) {
        std::cerr << "system theme palette contract failed\n";
        return 10;
    }

    if (!ohmymeme::suggestion_theme_refresh_message(WM_SETTINGCHANGE) ||
        !ohmymeme::suggestion_theme_refresh_message(WM_THEMECHANGED) ||
        ohmymeme::suggestion_theme_refresh_message(WM_PAINT)) {
        std::cerr << "theme refresh message contract failed\n";
        return 11;
    }

    if (ohmymeme::suggestion_back_buffer_needs_resize({480, 80},
                                                       {480, 80}) ||
        !ohmymeme::suggestion_back_buffer_needs_resize({480, 80},
                                                        {720, 120}) ||
        !ohmymeme::suggestion_back_buffer_needs_resize({0, 0}, {480, 80}) ||
        !ohmymeme::suggestion_back_buffer_needs_resize({480, 80}, {0, 0})) {
        std::cerr << "back buffer resize contract failed\n";
        return 12;
    }

    return 0;
}
