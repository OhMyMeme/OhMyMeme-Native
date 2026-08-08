#pragma once

#include <filesystem>

namespace ohmymeme {

// Applies copy modes 0-3 and returns a persistent source or versioned cache.
std::filesystem::path prepare_copy_image(
    const std::filesystem::path& source, int mode, int maximum_size,
    const std::filesystem::path& temporary_directory);

// Restores a mode-0 STG3 payload byte-for-byte to the requested path.
bool decode_stg3(const std::filesystem::path& source,
                 const std::filesystem::path& destination);

}  // namespace ohmymeme
