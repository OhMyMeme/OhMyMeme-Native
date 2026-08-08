#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <filesystem>
#include <functional>
#include <cstdint>
#include <string>

namespace ohmymeme {

class Database;

struct ExternalDragResult {
    bool ok = false;
    bool dropped = false;
    std::string error;
    std::string target = "unknown";
    std::string delivery = "fallback_image";
};

struct ExternalTargetProbe {
    std::string target = "unknown";
    std::filesystem::path executable;
    std::string version;
    bool window_valid = false;
};

struct ExternalDragCallbacks {
    std::function<ExternalDragResult(const std::filesystem::path&)> start;
    std::function<void()> hide;
    std::function<void(bool)> set_source_drop_enabled;
};

// Binds external file drag and applies success-only recent/hide semantics.
void bind_external_drag_api(BridgeDispatcher& bridge, Database& database,
                            const std::filesystem::path& cache_directory,
                            const ExternalDragCallbacks& callbacks);

// Starts a Windows OLE copy drag for one existing file.
ExternalDragResult start_file_drag(const std::filesystem::path& path);

ExternalTargetProbe probe_target(std::uintptr_t native_window);

bool can_send_native_sticker(const ExternalTargetProbe& target);

ExternalDragResult send_native_sticker(
    const std::filesystem::path& path, const ExternalTargetProbe& target);

ExternalDragResult send_fallback(const std::filesystem::path& path);

// Classifies a target executable path without touching the target process.
std::string classify_external_target(const std::filesystem::path& executable);

}  // namespace ohmymeme
