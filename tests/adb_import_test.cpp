#include "ohmymeme/adb_import.h"

#include "ohmymeme/bridge_dispatcher.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::uint16_t little16(const unsigned char* value) {
    return static_cast<std::uint16_t>(value[0]) |
           (static_cast<std::uint16_t>(value[1]) << 8);
}

bool all_zip_entries_are_utf8(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    const std::vector<unsigned char> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    bool found = false;
    for (std::size_t index = 0; index + 10 <= bytes.size(); ++index) {
        if (bytes[index] != 0x50 || bytes[index + 1] != 0x4b ||
            bytes[index + 2] != 0x01 || bytes[index + 3] != 0x02) {
            continue;
        }
        found = true;
        if ((little16(bytes.data() + index + 8) & 0x0800U) == 0) {
            return false;
        }
    }
    return found;
}

}  // namespace

int main() {
    if (ohmymeme::detect_adb_image_extension("\x89PNG\r\n") != ".png" ||
        ohmymeme::detect_adb_image_extension("\xff\xd8\xff") != ".jpg" ||
        ohmymeme::detect_adb_image_extension("GIF89a") != ".gif" ||
        ohmymeme::detect_adb_image_extension("RIFFxxxxWEBP") != ".webp" ||
        ohmymeme::detect_adb_image_extension("BM") != ".bmp" ||
        !ohmymeme::detect_adb_image_extension("RIFFxxxxWAVE").empty() ||
        !ohmymeme::detect_adb_image_extension("not-an-image").empty()) {
        return 1;
    }

    const auto root = std::filesystem::temp_directory_path() /
                      L"ohmymeme-native-adb-import-test";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    const auto source = root / L"中文源目录";
    const auto extracted = root / L"中文解压目录";
    const auto archive = root / L"中文缓存.zip";
    std::filesystem::create_directories(source);
    std::ofstream(source / L"表情.png", std::ios::binary) << "png-data";
    std::ofstream(source / L"animation.gif", std::ios::binary) << "gif-data";
    ohmymeme::AdbImportService service(root);
    if (!service.package_zip(source, archive) ||
        !all_zip_entries_are_utf8(archive) ||
        !service.extract_zip(archive, extracted)) {
        return 2;
    }
    std::ifstream png(extracted / L"表情.png", std::ios::binary);
    std::ifstream gif(extracted / L"animation.gif", std::ios::binary);
    const std::string png_bytes{std::istreambuf_iterator<char>(png),
                                std::istreambuf_iterator<char>()};
    const std::string gif_bytes{std::istreambuf_iterator<char>(gif),
                                std::istreambuf_iterator<char>()};
    if (png_bytes != "png-data" || gif_bytes != "gif-data") {
        return 3;
    }
    const auto initial = service.progress();
    if (initial.at("status") != "idle" || initial.at("progress") != 0) {
        return 4;
    }

    const auto invalid_archive = root / L"invalid-source.zip";
    bool invalid_threw = false;
    try {
        if (service.package_zip(root / L"missing-source", invalid_archive)) {
            return 5;
        }
    } catch (...) {
        invalid_threw = true;
    }
    if (invalid_threw || std::filesystem::exists(invalid_archive)) {
        return 6;
    }

    const auto cancelled_archive = root / L"cancelled.zip";
    ohmymeme::AdbImportService cancelled_service(root);
    cancelled_service.cancel();
    if (cancelled_service.package_zip(source, cancelled_archive) ||
        std::filesystem::exists(cancelled_archive)) {
        return 7;
    }

    bool folder_opened = false;
    bool help_opened = false;
    ohmymeme::AdbImportCallbacks callbacks;
    callbacks.open_folder = [&folder_opened] {
        folder_opened = true;
        return true;
    };
    callbacks.open_help = [&help_opened] {
        help_opened = true;
        return true;
    };
    ohmymeme::BridgeDispatcher bridge;
    ohmymeme::bind_adb_import_api(bridge, service, callbacks);
    const auto folder = nlohmann::json::parse(bridge.dispatch(
        R"({"id":1,"method":"open_adb_folder","args":[]})"));
    const auto help = nlohmann::json::parse(bridge.dispatch(
        R"({"id":2,"method":"open_adb_help","args":[]})"));
    const auto progress = nlohmann::json::parse(bridge.dispatch(
        R"({"id":3,"method":"get_qq_import_progress","args":[]})"));
    const auto save = nlohmann::json::parse(bridge.dispatch(
        R"({"id":4,"method":"save_qq_zip","args":[]})"));
    if (!folder.at("result").get<bool>() ||
        !help.at("result").get<bool>() || !folder_opened || !help_opened ||
        progress.at("result").at("status") != "idle" ||
        save.at("result").at("ok").get<bool>() ||
        save.at("result").at("error") != "没有可保存的 ZIP") {
        return 8;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
