#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ohmymeme {

struct DictionaryPackageManifest {
    std::string version;
    std::string payload_sha256;
    std::string signature_hex;
    std::string key_id;
};

enum class DictionaryUpdateStatus {
    installed,
    not_configured,
    invalid_manifest,
    hash_mismatch,
    signature_invalid,
    rollback_rejected,
    download_failed,
    install_failed,
};

struct DictionaryUpdateResult {
    DictionaryUpdateStatus status = DictionaryUpdateStatus::not_configured;
    std::string error;
};

struct DictionaryUpdateConfig {
    std::filesystem::path active_path;
    std::string active_version;
    std::vector<std::uint8_t> pinned_public_key;
    std::function<bool(const std::filesystem::path&)> download_package;
};

// Verifies a signed dictionary payload and atomically installs it when newer.
[[nodiscard]] DictionaryUpdateResult install_signed_dictionary(
    const DictionaryPackageManifest& manifest, const std::string& payload,
    const DictionaryUpdateConfig& config);

// Converts the verifier status to a stable API string.
[[nodiscard]] const char* dictionary_update_status_name(
    DictionaryUpdateStatus status);

}  // namespace ohmymeme
