#pragma once

#include <filesystem>

namespace ohmymeme {

std::filesystem::path resolve_data_root(
    const std::filesystem::path& bootstrap_file,
    const std::filesystem::path& default_root);

bool write_data_root(const std::filesystem::path& bootstrap_file,
                     const std::filesystem::path& data_root);

bool data_root_is_allowed(const std::filesystem::path& data_root,
                          const std::filesystem::path& install_directory,
                          const std::filesystem::path& windows_directory);

bool ensure_data_root_writable(const std::filesystem::path& data_root);

std::wstring singleton_mutex_name(
    const std::filesystem::path& executable_path);

}  // namespace ohmymeme
