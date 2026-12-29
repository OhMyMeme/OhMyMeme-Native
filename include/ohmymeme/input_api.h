#pragma once

#include "ohmymeme/bridge_dispatcher.h"
#include "ohmymeme/import_service.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <vector>

namespace ohmymeme {

class Database;

struct InputApiCallbacks {
    std::function<std::vector<std::filesystem::path>()> select_files;
    std::function<std::filesystem::path()> select_directory;
    std::function<std::vector<std::filesystem::path>()> clipboard_files;
    std::function<void()> cleanup_clipboard_files;
    std::function<void()> memes_changed;
};

// Binds dialog and clipboard imports to the shared atomic import service.
void bind_input_api(BridgeDispatcher& bridge, Database& database,
                    const std::filesystem::path& cache_directory,
                    const std::filesystem::path& manifest_path,
                    const InputApiCallbacks& callbacks,
                    bool include_clipboard = true,
                    const ImportOptions& options = {});

// Opens the Windows image multi-select dialog for an explicit owner window.
std::vector<std::filesystem::path> select_image_files(std::uintptr_t owner);

// Opens a Windows directory picker for recursive folder imports.
std::filesystem::path select_image_directory(std::uintptr_t owner);

// Extracts supported file/drop/raw-image clipboard content into readable paths.
std::vector<std::filesystem::path> clipboard_image_files(std::uintptr_t owner);

// Removes only clipboard files created in the process-scoped temporary root.
void cleanup_clipboard_image_files();

}  // namespace ohmymeme
