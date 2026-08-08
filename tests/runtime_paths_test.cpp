#include "ohmymeme/runtime_paths.h"

#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeRuntimePathsTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto bootstrap = root / L"config" / L"data-root.txt";
    const auto fallback = root / L"default";
    const auto install = root / L"app";
    const auto windows = root / L"Windows";
    const auto selected = root / L"选择的表情包目录";

    if (ohmymeme::resolve_data_root(bootstrap, fallback) != fallback) {
        std::cerr << "missing bootstrap did not use fallback\n";
        return 1;
    }
    if (!ohmymeme::write_data_root(bootstrap, selected)) {
        std::cerr << "bootstrap write failed\n";
        return 1;
    }
    if (ohmymeme::resolve_data_root(bootstrap, fallback) != selected) {
        std::cerr << "selected data root was not restored\n";
        return 1;
    }
    std::ofstream invalid(bootstrap, std::ios::binary | std::ios::trunc);
    invalid << "relative\\path\n";
    invalid.close();
    if (ohmymeme::resolve_data_root(bootstrap, fallback) != fallback) {
        std::cerr << "relative bootstrap path was accepted\n";
        return 1;
    }
    if (ohmymeme::data_root_is_allowed(install, install, windows) ||
        ohmymeme::data_root_is_allowed(install / L"data", install, windows) ||
        ohmymeme::data_root_is_allowed(windows / L"Temp", install, windows) ||
        !ohmymeme::data_root_is_allowed(selected, install, windows)) {
        std::cerr << "data root containment validation failed\n";
        return 1;
    }
    if (!ohmymeme::ensure_data_root_writable(selected)) {
        std::cerr << "writable data root was rejected\n";
        return 1;
    }
    const auto file_instead_of_directory = root / L"not-a-directory";
    std::ofstream(file_instead_of_directory) << "file";
    if (ohmymeme::ensure_data_root_writable(file_instead_of_directory)) {
        std::cerr << "file path was accepted as a writable data root\n";
        return 1;
    }
    const auto first_mutex = ohmymeme::singleton_mutex_name(
        install / L"ohmymeme_native.exe");
    const auto same_mutex = ohmymeme::singleton_mutex_name(
        install / L"." / L"OHMYMEME_NATIVE.EXE");
    const auto second_mutex = ohmymeme::singleton_mutex_name(
        root / L"other-app" / L"ohmymeme_native.exe");
    if (first_mutex.empty() || first_mutex != same_mutex ||
        first_mutex == second_mutex) {
        std::cerr << "per-install singleton identity failed\n";
        return 1;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
