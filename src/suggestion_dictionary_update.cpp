#include "ohmymeme/suggestion_dictionary_update.h"

#include "ohmymeme/embedding_index.h"

#include <openssl/evp.h>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <sstream>

namespace ohmymeme {
namespace {

std::vector<std::uint8_t> decode_hex(const std::string& value) {
    if (value.empty() || value.size() % 2 != 0) {
        return {};
    }
    std::vector<std::uint8_t> result;
    result.reserve(value.size() / 2);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        const auto hex = value.substr(i, 2);
        std::uint32_t byte = 0;
        std::istringstream stream(hex);
        stream >> std::hex >> byte;
        if (stream.fail() || byte > 0xff) {
            return {};
        }
        result.push_back(static_cast<std::uint8_t>(byte));
    }
    return result;
}

bool valid_version(const std::string& version) {
    if (version.empty() || version.size() > 64) {
        return false;
    }
    return std::all_of(version.begin(), version.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '.' || c == '-' || c == '_';
    });
}

std::vector<std::uint64_t> version_parts(const std::string& version) {
    std::vector<std::uint64_t> parts;
    std::stringstream stream(version);
    std::string part;
    while (std::getline(stream, part, '.')) {
        std::uint64_t value = 0;
        for (const auto c : part) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                value = (std::numeric_limits<std::uint64_t>::max)();
                break;
            }
            const auto digit = static_cast<std::uint64_t>(c - '0');
            if (value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) {
                value = (std::numeric_limits<std::uint64_t>::max)();
                break;
            }
            value = value * 10 + digit;
        }
        parts.push_back(value);
    }
    return parts;
}

bool newer_than(const std::string& candidate, const std::string& active) {
    if (active.empty()) {
        return true;
    }
    const auto left = version_parts(candidate);
    const auto right = version_parts(active);
    const auto count = left.size() > right.size() ? left.size() : right.size();
    for (std::size_t index = 0; index < count; ++index) {
        const auto candidate_part = index < left.size() ? left[index] : 0;
        const auto active_part = index < right.size() ? right[index] : 0;
        if (candidate_part != active_part) {
            return candidate_part > active_part;
        }
    }
    return false;
}

bool verify_signature(const std::string& payload,
                      const std::vector<std::uint8_t>& signature,
                      const std::vector<std::uint8_t>& public_key) {
    if (signature.size() != 64 || public_key.size() != 32) {
        return false;
    }
    auto* key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr,
                                            public_key.data(), public_key.size());
    if (!key) {
        return false;
    }
    auto* context = EVP_MD_CTX_new();
    const auto initialized = context &&
                             EVP_DigestVerifyInit(context, nullptr, nullptr,
                                                  nullptr, key) == 1;
    const auto verified = initialized &&
                          EVP_DigestVerify(
                              context, signature.data(), signature.size(),
                              reinterpret_cast<const unsigned char*>(payload.data()),
                              payload.size()) == 1;
    EVP_MD_CTX_free(context);
    EVP_PKEY_free(key);
    return verified;
}

bool atomic_replace(const std::filesystem::path& temporary,
                    const std::filesystem::path& active) {
    if (!std::filesystem::exists(active)) {
        return MoveFileExW(temporary.c_str(), active.c_str(),
                           MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (ReplaceFileW(active.c_str(), temporary.c_str(), nullptr,
                     REPLACEFILE_WRITE_THROUGH, nullptr, nullptr)) {
        return true;
    }
    return MoveFileExW(temporary.c_str(), active.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
           FALSE;
}

}  // namespace

const char* dictionary_update_status_name(DictionaryUpdateStatus status) {
    switch (status) {
        case DictionaryUpdateStatus::installed:
            return "installed";
        case DictionaryUpdateStatus::invalid_manifest:
            return "invalid_manifest";
        case DictionaryUpdateStatus::hash_mismatch:
            return "hash_mismatch";
        case DictionaryUpdateStatus::signature_invalid:
            return "signature_invalid";
        case DictionaryUpdateStatus::rollback_rejected:
            return "rollback_rejected";
        case DictionaryUpdateStatus::download_failed:
            return "download_failed";
        case DictionaryUpdateStatus::install_failed:
            return "install_failed";
        case DictionaryUpdateStatus::not_configured:
        default:
            return "not_configured";
    }
}

DictionaryUpdateResult install_signed_dictionary(
    const DictionaryPackageManifest& manifest, const std::string& payload,
    const DictionaryUpdateConfig& config) {
    if (config.pinned_public_key.empty() || !config.download_package) {
        return {DictionaryUpdateStatus::not_configured, "update_not_configured"};
    }
    if (!valid_version(manifest.version) || manifest.payload_sha256.empty() ||
        manifest.signature_hex.empty() || manifest.key_id.empty()) {
        return {DictionaryUpdateStatus::invalid_manifest, "manifest_invalid"};
    }
    if (!newer_than(manifest.version, config.active_version)) {
        return {DictionaryUpdateStatus::rollback_rejected, "version_not_newer"};
    }
    if (sha256_bytes(payload) != manifest.payload_sha256) {
        return {DictionaryUpdateStatus::hash_mismatch, "payload_hash_mismatch"};
    }
    const auto signature = decode_hex(manifest.signature_hex);
    if (!verify_signature(payload, signature, config.pinned_public_key)) {
        return {DictionaryUpdateStatus::signature_invalid, "signature_invalid"};
    }

    const auto temporary = config.active_path.wstring() + L".part";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
        return {DictionaryUpdateStatus::install_failed, "temporary_open_failed"};
    }
    output.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    output.close();
    if (!output) {
        std::error_code error;
        std::filesystem::remove(temporary, error);
        return {DictionaryUpdateStatus::install_failed, "temporary_write_failed"};
    }
    if (!atomic_replace(temporary, config.active_path)) {
        std::error_code error;
        std::filesystem::remove(temporary, error);
        return {DictionaryUpdateStatus::install_failed, "atomic_replace_failed"};
    }
    return {DictionaryUpdateStatus::installed, {}};
}

}  // namespace ohmymeme
