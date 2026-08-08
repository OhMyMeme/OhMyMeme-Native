#pragma once

#include <filesystem>

namespace ohmymeme {

// Creates or reuses an atomically written PNG thumbnail.
bool ensure_thumbnail(const std::filesystem::path& source,
                      const std::filesystem::path& destination,
                      int maximum_size);

}  // namespace ohmymeme
