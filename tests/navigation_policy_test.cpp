#include "ohmymeme/navigation_policy.h"

int main() {
    constexpr unsigned short port = 6745;
    if (!ohmymeme::is_allowed_webview_navigation(
            L"http://127.0.0.1:6745/", port) ||
        !ohmymeme::is_allowed_webview_navigation(
            L"http://127.0.0.1:6745/settings/?tab=sync#provider", port)) {
        return 1;
    }
    if (ohmymeme::is_allowed_webview_navigation(
            L"file:///C:/Users/Test/image.jpg", port) ||
        ohmymeme::is_allowed_webview_navigation(
            L"https://127.0.0.1:6745/", port) ||
        ohmymeme::is_allowed_webview_navigation(
            L"http://127.0.0.1:6746/", port) ||
        ohmymeme::is_allowed_webview_navigation(
            L"http://127.0.0.1.example:6745/", port) ||
        ohmymeme::is_allowed_webview_navigation(
            L"http://localhost:6745/", port)) {
        return 2;
    }
    return 0;
}
