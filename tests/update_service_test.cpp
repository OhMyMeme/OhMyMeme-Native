#include "ohmymeme/update_service.h"

#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    if (ohmymeme::compare_versions("1.2.3", "1.2.2") <= 0 ||
        ohmymeme::compare_versions("1.10.0", "1.9.9") <= 0 ||
        ohmymeme::compare_versions("0.1.0-alpha.2", "0.1.0-alpha.1") <= 0 ||
        ohmymeme::compare_versions(
            "0.1.0-alpha.999999999999999999999999999999",
            "0.1.0-alpha.2") <= 0 ||
        ohmymeme::compare_versions("0.1.0", "0.1.0-rc.9") <= 0 ||
        ohmymeme::compare_versions("bad", "0.1.0") != 0 ||
        ohmymeme::compare_versions("01.2.3", "1.2.3") != 0 ||
        ohmymeme::compare_versions("1.2.3-alpha.01", "1.2.3-alpha.1") != 0) {
        std::cerr << "semantic version comparison failed\n";
        return 1;
    }

    const nlohmann::json releases = nlohmann::json::array({
        {{"tag_name", "v0.1.0-alpha.2"},
         {"prerelease", true},
         {"assets", nlohmann::json::array(
                        {{{"name", "OhMyMeme-0.9.0-setup.exe"},
                          {"browser_download_url", "https://invalid/python"}},
                         {{"name", "OhMyMemeNative-0.1.0-alpha.2-setup.exe"},
                          {"browser_download_url",
                           "https://github.com/TNTXZ/OhMyMeme/releases/"
                           "download/v0.1.0-alpha.2/"
                           "OhMyMemeNative-0.1.0-alpha.2-setup.exe"}},
                         {{"name",
                           "OhMyMemeNative-0.1.0-alpha.2-setup.exe.sha256"},
                          {"browser_download_url",
                           "https://github.com/TNTXZ/OhMyMeme/releases/"
                           "download/v0.1.0-alpha.2/"
                           "OhMyMemeNative-0.1.0-alpha.2-setup.exe.sha256"}}})}},
        {{"tag_name", "v0.2.0-alpha.1"},
         {"prerelease", true},
         {"assets", nlohmann::json::array(
                        {{{"name", "OhMyMemeNative-0.2.0-alpha.1-setup.exe"},
                          {"browser_download_url", "https://invalid/no-hash"}}})}},
    });
    const auto selected =
        ohmymeme::select_release(releases, "0.1.0-alpha.1");
    if (selected.at("latest") != "0.1.0-alpha.2" ||
        selected.at("download_url") !=
            "https://github.com/TNTXZ/OhMyMeme/releases/download/"
            "v0.1.0-alpha.2/OhMyMemeNative-0.1.0-alpha.2-setup.exe" ||
        selected.at("checksum_url") !=
            "https://github.com/TNTXZ/OhMyMeme/releases/download/"
            "v0.1.0-alpha.2/"
            "OhMyMemeNative-0.1.0-alpha.2-setup.exe.sha256" ||
        !selected.at("has_update").get<bool>() ||
        selected.at("error") != "") {
        std::cerr << "strict Native release selection failed\n";
        return 2;
    }

    const auto stable = ohmymeme::select_release(releases, "0.1.0");
    if (stable.at("has_update").get<bool>() || stable.at("latest") != "") {
        std::cerr << "stable channel accepted a prerelease\n";
        return 3;
    }

    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-native-update-validation-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto installer = root / "OhMyMemeNative-0.1.0-setup.exe";
    std::ofstream(installer, std::ios::binary) << "abc";
    constexpr char kAbcSha256[] =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    bool verifier_called = false;
    const auto verifier = [&verifier_called](const auto& path,
                                             const auto& publisher) {
        verifier_called = true;
        return path.filename() == "OhMyMemeNative-0.1.0-setup.exe" &&
               publisher == "Trusted Native Publisher";
    };
    if (!ohmymeme::validate_update_installer(
            installer, kAbcSha256, "Trusted Native Publisher", verifier) ||
        !verifier_called ||
        ohmymeme::validate_update_installer(
            installer, std::string(64, '0'), "Trusted Native Publisher",
            verifier) ||
        ohmymeme::validate_update_installer(installer, kAbcSha256, "",
                                            verifier) ||
        ohmymeme::validate_update_installer(
            installer, kAbcSha256, "Trusted Native Publisher",
            [](const auto&, const auto&) { return false; })) {
        std::cerr << "fail-closed installer validation failed\n";
        return 4;
    }

    ohmymeme::UpdateService updater;
    if (updater.start_download("") ||
        updater.start_download("https://invalid/unapproved") ||
        updater.run_downloaded_installer() ||
        updater.run_downloaded_installer(
            installer, "https://invalid/unapproved")) {
        std::cerr << "invalid updater state was accepted\n";
        return 5;
    }
    const auto state = updater.progress();
    if (state.at("status") != "idle" || state.at("progress") != 0 ||
        !state.at("path").is_null()) {
        std::cerr << "initial download state mismatch\n";
        return 6;
    }

    std::filesystem::remove_all(root, error);
    return 0;
}
