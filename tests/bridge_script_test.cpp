#include "ohmymeme/bridge_script.h"

#include <string_view>

namespace {

bool contains(std::string_view text, std::string_view part) {
    return text.find(part) != std::string_view::npos;
}

}  // namespace

int main() {
    const auto script = ohmymeme::bridge_bootstrap_script();
    if (!contains(script, "window.pywebview")) {
        return 1;
    }
    if (!contains(script, "chrome.webview.postMessage")) {
        return 2;
    }
    if (!contains(script, "new Promise")) {
        return 3;
    }
    if (!contains(script, "response.ok")) {
        return 4;
    }
    if (!contains(script, "pending.delete")) {
        return 5;
    }
    if (!contains(script, "pywebviewready")) {
        return 6;
    }
    return 0;
}
