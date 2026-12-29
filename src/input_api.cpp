#include "ohmymeme/input_api.h"

#include "ohmymeme/database.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/manifest.h"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <array>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <stdexcept>
#include <string>

namespace ohmymeme {
namespace {

std::filesystem::path clipboard_root() {
    return std::filesystem::temp_directory_path() /
           (L"OhMyMemeNativeClipboard-" + std::to_wstring(GetCurrentProcessId()));
}

void write_clipboard_bytes(UINT format, const wchar_t* extension,
                           std::vector<std::filesystem::path>& paths) {
    if (!IsClipboardFormatAvailable(format)) {
        return;
    }
    HANDLE handle = GetClipboardData(format);
    if (handle == nullptr) {
        return;
    }
    const auto size = GlobalSize(handle);
    const auto* data = static_cast<const char*>(GlobalLock(handle));
    if (data == nullptr || size == 0) {
        return;
    }
    const auto root = clipboard_root();
    std::filesystem::create_directories(root);
    const auto path = root / (L"clipboard" + std::wstring(extension));
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(data, static_cast<std::streamsize>(size));
    GlobalUnlock(handle);
    if (output) {
        paths.push_back(path);
    }
}

void write_clipboard_dib(std::vector<std::filesystem::path>& paths) {
    if (!IsClipboardFormatAvailable(CF_DIB)) {
        return;
    }
    HANDLE handle = GetClipboardData(CF_DIB);
    const auto size = handle != nullptr ? GlobalSize(handle) : 0;
    const auto* data =
        handle != nullptr ? static_cast<const unsigned char*>(GlobalLock(handle))
                          : nullptr;
    if (data == nullptr || size < sizeof(BITMAPINFOHEADER)) {
        return;
    }
    const auto* info = reinterpret_cast<const BITMAPINFOHEADER*>(data);
    std::size_t pixel_offset = info->biSize;
    if (info->biBitCount <= 8) {
        const auto colors = info->biClrUsed != 0
                                ? info->biClrUsed
                                : (1U << info->biBitCount);
        pixel_offset += static_cast<std::size_t>(colors) * sizeof(RGBQUAD);
    } else if (info->biCompression == BI_BITFIELDS &&
               info->biSize == sizeof(BITMAPINFOHEADER)) {
        pixel_offset += 3 * sizeof(DWORD);
    }
    BITMAPFILEHEADER header{};
    header.bfType = 0x4d42;
    header.bfSize = static_cast<DWORD>(sizeof(header) + size);
    header.bfOffBits =
        static_cast<DWORD>(sizeof(header) + (std::min)(pixel_offset, size));
    const auto root = clipboard_root();
    std::filesystem::create_directories(root);
    const auto path = root / L"clipboard.bmp";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    output.write(reinterpret_cast<const char*>(data),
                 static_cast<std::streamsize>(size));
    GlobalUnlock(handle);
    if (output) {
        paths.push_back(path);
    }
}

std::vector<ImportRecord> records_from_paths(
    const std::vector<std::filesystem::path>& paths) {
    std::vector<ImportRecord> records;
    records.reserve(paths.size());
    for (const auto& path : paths) {
        records.push_back({path, {}});
    }
    return records;
}

bool supported_image_extension(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t value) { return static_cast<wchar_t>(::towlower(value)); });
    return extension == L".png" || extension == L".jpg" ||
           extension == L".jpeg" || extension == L".gif" ||
           extension == L".webp" || extension == L".bmp";
}

bool is_reparse_point(const std::filesystem::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::vector<std::filesystem::path> collect_folder_images(
    const std::filesystem::path& root, std::size_t& skipped) {
    std::vector<std::filesystem::path> paths;
    if (root.empty() || !std::filesystem::is_directory(root)) return paths;
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, error);
    const std::filesystem::recursive_directory_iterator end;
    while (it != end) {
        const auto current = it->path();
        const auto reparse_point = is_reparse_point(current);
        if (it->is_directory(error)) {
            if (reparse_point) it.disable_recursion_pending();
        } else if (it->is_regular_file(error)) {
            if (reparse_point) {
                ++skipped;
            } else if (supported_image_extension(current) ||
                       probe_image(current).valid) {
                paths.push_back(current);
            } else {
                ++skipped;
            }
        }
        error.clear();
        it.increment(error);
    }
    std::sort(paths.begin(), paths.end(),
              [](const auto& left, const auto& right) {
                  return left.generic_wstring() < right.generic_wstring();
              });
    return paths;
}

}  // namespace

void bind_input_api(BridgeDispatcher& bridge, Database& database,
                    const std::filesystem::path& cache_directory,
                    const std::filesystem::path& manifest_path,
                    const InputApiCallbacks& callbacks,
                    bool include_clipboard,
                    const ImportOptions& options) {
    bridge.bind("import_memes", [&database, cache_directory, manifest_path,
                                  callbacks, options](const BridgeDispatcher::Json& args) {
        if (!args.empty()) {
            throw std::invalid_argument("import_memes takes no arguments");
        }
        const auto paths = callbacks.select_files
                               ? callbacks.select_files()
                               : std::vector<std::filesystem::path>{};
        if (paths.empty()) {
            return BridgeDispatcher::Json(false);
        }
        import_meme_files_with_limits(database, cache_directory,
                                       records_from_paths(paths), std::nullopt,
                                       options);
        build_manifest(database, cache_directory, manifest_path);
        if (callbacks.memes_changed) {
            callbacks.memes_changed();
        }
        return BridgeDispatcher::Json(true);
    });
    bridge.bind("import_folder",
                [&database, cache_directory, manifest_path,
                 callbacks, options](const BridgeDispatcher::Json& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "import_folder takes no arguments");
                    }
                    const auto root = callbacks.select_directory
                                          ? callbacks.select_directory()
                                          : std::filesystem::path{};
                    if (root.empty()) {
                        return BridgeDispatcher::Json{{"ok", false},
                                                      {"cancelled", true}};
                    }
                    std::size_t skipped = 0;
                    const auto paths = collect_folder_images(root, skipped);
                    const auto result = import_meme_files_with_limits(
                        database, cache_directory, records_from_paths(paths),
                        std::nullopt, options);
                    if (result.value("imported", 0U) > 0) {
                        build_manifest(database, cache_directory, manifest_path);
                        if (callbacks.memes_changed) {
                            callbacks.memes_changed();
                        }
                    }
                    return BridgeDispatcher::Json{
                        {"ok", true},
                        {"scanned", paths.size() + skipped},
                        {"imported", result.value("imported", 0U)},
                        {"duplicates", result.value("duplicates", 0U)},
                        {"failed", result.value("failed", 0U)},
                        {"skipped", skipped}};
                });
    if (!include_clipboard) {
        return;
    }
    bridge.bind("import_from_clipboard",
                [&database, cache_directory, manifest_path,
                 callbacks, options](const BridgeDispatcher::Json& args) {
                    if (!args.empty()) {
                        throw std::invalid_argument(
                            "import_from_clipboard takes no arguments");
                    }
                    const auto paths = callbacks.clipboard_files
                                           ? callbacks.clipboard_files()
                                           : std::vector<std::filesystem::path>{};
                    if (paths.empty()) {
                        return BridgeDispatcher::Json{{"ok", false},
                                                      {"error", "clipboard_empty"}};
                    }
                    auto result = import_meme_files_with_limits(
                        database, cache_directory, records_from_paths(paths),
                        std::nullopt, options);
                    if (callbacks.cleanup_clipboard_files) {
                        callbacks.cleanup_clipboard_files();
                    }
                    if (result.at("imported").get<long long>() > 0) {
                        build_manifest(database, cache_directory, manifest_path);
                        if (callbacks.memes_changed) {
                            callbacks.memes_changed();
                        }
                    }
                    if (result.at("ids").empty()) {
                        return BridgeDispatcher::Json{{"ok", true},
                                                      {"id", 0},
                                                      {"name", "未命名"}};
                    }
                    const auto id = result.at("ids").at(0).get<long long>();
                    const auto row = database.get_by_id(id);
                    auto name = row.is_null()
                                    ? std::string()
                                    : row.value("original_name", std::string());
                    if (name.empty()) {
                        name = "未命名";
                    }
                    return BridgeDispatcher::Json{{"ok", true},
                                                  {"id", id},
                                                  {"name", name}};
                });
}

std::vector<std::filesystem::path> select_image_files(std::uintptr_t owner) {
    std::vector<wchar_t> buffer(65536, L'\0');
    constexpr wchar_t filter[] =
        L"图片文件 (*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp)\0"
        L"*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp\0\0";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = reinterpret_cast<HWND>(owner);
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT |
                   OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) {
        return {};
    }
    const std::filesystem::path first(buffer.data());
    const wchar_t* cursor = buffer.data() + first.wstring().size() + 1;
    if (*cursor == L'\0') {
        return {first};
    }
    std::vector<std::filesystem::path> paths;
    while (*cursor != L'\0') {
        const std::filesystem::path name(cursor);
        paths.push_back(first / name);
        cursor += name.wstring().size() + 1;
    }
    return paths;
}

std::filesystem::path select_image_directory(std::uintptr_t owner) {
    BROWSEINFOW dialog{};
    dialog.hwndOwner = reinterpret_cast<HWND>(owner);
    dialog.lpszTitle = L"选择表情包文件夹";
    dialog.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE item = SHBrowseForFolderW(&dialog);
    if (item == nullptr) return {};
    std::wstring path(32768, L'\0');
    const bool resolved = SHGetPathFromIDListW(item, path.data()) != FALSE;
    CoTaskMemFree(item);
    if (!resolved) return {};
    path.resize(std::wcslen(path.c_str()));
    return std::filesystem::path(path);
}

std::vector<std::filesystem::path> clipboard_image_files(std::uintptr_t owner) {
    std::vector<std::filesystem::path> paths;
    cleanup_clipboard_image_files();
    if (!OpenClipboard(reinterpret_cast<HWND>(owner))) {
        return paths;
    }
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
        const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
        for (UINT index = 0; index < count; ++index) {
            const UINT length = DragQueryFileW(drop, index, nullptr, 0);
            std::wstring value(length + 1, L'\0');
            DragQueryFileW(drop, index, value.data(), length + 1);
            value.resize(length);
            if (std::filesystem::is_regular_file(value)) {
                paths.emplace_back(value);
            }
        }
    }
    if (paths.empty()) {
        write_clipboard_bytes(RegisterClipboardFormatW(L"PNG"), L".png", paths);
        write_clipboard_bytes(RegisterClipboardFormatW(L"GIF"), L".gif", paths);
        write_clipboard_bytes(RegisterClipboardFormatW(L"WebP"), L".webp", paths);
    }
    if (paths.empty()) {
        write_clipboard_dib(paths);
    }
    CloseClipboard();
    return paths;
}

void cleanup_clipboard_image_files() {
    std::error_code error;
    const auto root = clipboard_root();
    if (root.filename().wstring().starts_with(L"OhMyMemeNativeClipboard-")) {
        std::filesystem::remove_all(root, error);
    }
}

}  // namespace ohmymeme
