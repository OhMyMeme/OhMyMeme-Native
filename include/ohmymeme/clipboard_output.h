#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

class Database;
class SettingsStore;

struct ClipboardNamedFormat {
    std::wstring name;
    std::vector<unsigned char> bytes;
};

struct ClipboardPayload {
    std::vector<unsigned char> dib;
    std::vector<unsigned char> hdrop;
    std::wstring custom_format;
    std::vector<unsigned char> custom_bytes;
    std::vector<ClipboardNamedFormat> named_formats;
};

struct ClipboardOutputCallbacks {
    std::function<bool(const ClipboardPayload&)> write;
    std::function<void()> hide;
};

// Converts one supported image into Windows clipboard transfer formats.
ClipboardPayload prepare_clipboard_payload(const std::filesystem::path& path);

// Builds the QQ rich-edit XML observed in a native sticker copy operation.
std::vector<unsigned char> build_qq_rich_edit_format_bytes(
    const std::filesystem::path& path);

// Writes a prepared image payload to the current Windows clipboard.
bool write_clipboard_payload(const ClipboardPayload& payload,
                             std::uintptr_t owner);

// Binds copy_meme to media conversion, clipboard output, and recent use.
void bind_clipboard_output_api(BridgeDispatcher& bridge, Database& database,
                               SettingsStore& settings,
                               const std::filesystem::path& cache_directory,
                               const ClipboardOutputCallbacks& callbacks);

}  // namespace ohmymeme
