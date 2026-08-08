#include "ohmymeme/window_spec.h"
#include "ohmymeme/platform_util.h"

#include <string_view>

int main() {
    if (ohmymeme::webview_user_data_path(L"C:\\NativeData") !=
        std::filesystem::path(L"C:\\NativeData\\WebView2")) {
        return 9;
    }
    using namespace std::literals;

    const auto main = ohmymeme::main_window_spec();
    if (main.title != L"OhMyMeme Native"sv || main.width != 700 ||
        main.height != 500 || !main.resizable) {
        return 1;
    }

    const auto settings = ohmymeme::settings_window_spec();
    if (settings.title != L"设置 - OhMyMeme Native"sv ||
        settings.width != 460 || settings.height != 560 ||
        settings.resizable) {
        return 2;
    }
    if (ohmymeme::scale_window_dimension(700, 96) != 700 ||
        ohmymeme::scale_window_dimension(700, 144) != 1050 ||
        ohmymeme::scale_window_dimension(460, 144) != 690 ||
        ohmymeme::scale_window_dimension(560, 144) != 840) {
        return 3;
    }
    return 0;
}
