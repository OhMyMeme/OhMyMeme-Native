#include "ohmymeme/embedding_index.h"
#include "ohmymeme/suggestion_dictionary_update.h"

#include <openssl/evp.h>

#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      L"OhMyMemeNativeDictionaryUpdateTest";
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);

    const std::string payload = "thanks=thanks\n";
    const auto not_configured = ohmymeme::install_signed_dictionary(
        {}, payload, {root / L"active.dict", {}, {}, {}});
    if (not_configured.status !=
        ohmymeme::DictionaryUpdateStatus::not_configured) {
        return 1;
    }

    EVP_PKEY_CTX* key_context = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (!key_context || EVP_PKEY_keygen_init(key_context) != 1) {
        return 2;
    }
    EVP_PKEY* key = nullptr;
    if (EVP_PKEY_keygen(key_context, &key) != 1) {
        return 3;
    }
    std::vector<unsigned char> public_key(32);
    size_t public_key_size = public_key.size();
    if (EVP_PKEY_get_raw_public_key(key, public_key.data(), &public_key_size) !=
            1 ||
        public_key_size != 32) {
        return 4;
    }
    EVP_MD_CTX* signing_context = EVP_MD_CTX_new();
    if (!signing_context ||
        EVP_DigestSignInit(signing_context, nullptr, nullptr, nullptr, key) !=
            1) {
        return 5;
    }
    std::vector<unsigned char> signature(64);
    size_t signature_size = signature.size();
    if (EVP_DigestSign(signing_context, signature.data(), &signature_size,
                       reinterpret_cast<const unsigned char*>(payload.data()),
                       payload.size()) != 1 ||
        signature_size != 64) {
        return 6;
    }
    EVP_MD_CTX_free(signing_context);
    EVP_PKEY_free(key);
    EVP_PKEY_CTX_free(key_context);

    auto hex = [](const std::vector<unsigned char>& bytes) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result;
        for (const auto byte : bytes) {
            result.push_back(digits[byte >> 4]);
            result.push_back(digits[byte & 0xf]);
        }
        return result;
    };
    const ohmymeme::DictionaryPackageManifest manifest{
        "1.0.0", ohmymeme::sha256_bytes(payload), hex(signature), "fixture"};
    ohmymeme::DictionaryUpdateConfig config;
    config.active_path = root / L"active.dict";
    config.pinned_public_key = public_key;
    config.download_package = [](const auto&) { return true; };
    const auto installed = ohmymeme::install_signed_dictionary(
        manifest, payload, config);
    if (installed.status != ohmymeme::DictionaryUpdateStatus::installed) {
        return 7;
    }
    std::ifstream input(config.active_path, std::ios::binary);
    if (!input || std::string((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>()) != payload) {
        return 8;
    }

    auto bad_signature = manifest;
    bad_signature.signature_hex[0] = bad_signature.signature_hex[0] == '0' ? '1' : '0';
    config.active_version = "0.0.0";
    if (ohmymeme::install_signed_dictionary(bad_signature, payload, config)
            .status != ohmymeme::DictionaryUpdateStatus::signature_invalid) {
        return 9;
    }
    input.clear();
    input.close();
    input.open(config.active_path, std::ios::binary);
    if (!input || std::string((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>()) != payload) {
        return 10;
    }
    config.active_version = "1.0.0";
    if (ohmymeme::install_signed_dictionary(manifest, payload, config).status !=
        ohmymeme::DictionaryUpdateStatus::rollback_rejected) {
        return 11;
    }
    std::filesystem::remove_all(root, error);
    return 0;
}
