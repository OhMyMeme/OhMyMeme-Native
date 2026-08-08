#include "ohmymeme/legacy_crypto.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ohmymeme {
namespace {

using Bytes = std::vector<unsigned char>;

std::optional<Bytes> base64_decode(std::string_view encoded, bool url_safe) {
    if (encoded.empty() || encoded.size() % 4 != 0) {
        return std::nullopt;
    }
    std::string normalized(encoded);
    if (url_safe) {
        std::replace(normalized.begin(), normalized.end(), '-', '+');
        std::replace(normalized.begin(), normalized.end(), '_', '/');
    }
    Bytes decoded((normalized.size() / 4) * 3);
    const int decoded_size = EVP_DecodeBlock(
        decoded.data(),
        reinterpret_cast<const unsigned char*>(normalized.data()),
        static_cast<int>(normalized.size()));
    if (decoded_size < 0) {
        return std::nullopt;
    }
    std::size_t padding = 0;
    if (!normalized.empty() && normalized.back() == '=') {
        padding += 1;
    }
    if (normalized.size() > 1 && normalized[normalized.size() - 2] == '=') {
        padding += 1;
    }
    decoded.resize(static_cast<std::size_t>(decoded_size) - padding);
    return decoded;
}

std::string base64_url_encode(const unsigned char* data, std::size_t size) {
    std::string encoded(4 * ((size + 2) / 3), '\0');
    const int encoded_size = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(encoded.data()), data,
        static_cast<int>(size));
    encoded.resize(static_cast<std::size_t>(encoded_size));
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    return encoded;
}

std::optional<std::array<unsigned char, 32>> derive_key(
    std::string_view machine_id, const unsigned char* salt) {
    std::array<unsigned char, 32> key{};
    if (PKCS5_PBKDF2_HMAC(
            machine_id.data(), static_cast<int>(machine_id.size()), salt, 16,
            600000, EVP_sha256(), static_cast<int>(key.size()), key.data()) != 1) {
        return std::nullopt;
    }
    return key;
}

bool is_utf8(std::string_view text) {
    if (text.empty()) {
        return true;
    }
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), nullptr, 0) > 0;
}

std::optional<std::string> decrypt_fernet(
    std::string_view token_text,
    const std::array<unsigned char, 32>& key) {
    const auto decoded = base64_decode(token_text, true);
    if (!decoded || decoded->size() < 73 || decoded->front() != 0x80) {
        return std::nullopt;
    }
    const std::size_t signed_size = decoded->size() - 32;
    constexpr std::size_t cipher_offset = 1 + 8 + 16;
    if (signed_size <= cipher_offset ||
        (signed_size - cipher_offset) % 16 != 0) {
        return std::nullopt;
    }

    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    if (HMAC(EVP_sha256(), key.data(), 16, decoded->data(), signed_size,
             digest.data(), &digest_size) == nullptr ||
        digest_size != 32 ||
        CRYPTO_memcmp(digest.data(), decoded->data() + signed_size, 32) != 0) {
        return std::nullopt;
    }

    using CipherContext = std::unique_ptr<EVP_CIPHER_CTX,
                                          decltype(&EVP_CIPHER_CTX_free)>;
    CipherContext context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!context || EVP_DecryptInit_ex(context.get(), EVP_aes_128_cbc(), nullptr,
                                       key.data() + 16,
                                       decoded->data() + 9) != 1) {
        return std::nullopt;
    }

    const int cipher_size = static_cast<int>(signed_size - cipher_offset);
    Bytes plain(static_cast<std::size_t>(cipher_size) + 16);
    int first_size = 0;
    int final_size = 0;
    if (EVP_DecryptUpdate(context.get(), plain.data(), &first_size,
                          decoded->data() + cipher_offset, cipher_size) != 1 ||
        EVP_DecryptFinal_ex(context.get(), plain.data() + first_size,
                            &final_size) != 1) {
        return std::nullopt;
    }
    plain.resize(static_cast<std::size_t>(first_size + final_size));
    std::string result(plain.begin(), plain.end());
    return is_utf8(result) ? std::optional<std::string>(std::move(result))
                           : std::nullopt;
}

std::optional<std::string> decrypt_xor(
    const Bytes& token, const std::array<unsigned char, 32>& key) {
    const auto encoded_key = base64_url_encode(key.data(), key.size());
    std::string result(token.size(), '\0');
    for (std::size_t index = 0; index < token.size(); ++index) {
        result[index] = static_cast<char>(
            token[index] ^ static_cast<unsigned char>(
                               encoded_key[index % encoded_key.size()]));
    }
    return is_utf8(result) ? std::optional<std::string>(std::move(result))
                           : std::nullopt;
}

}  // namespace

std::string decrypt_legacy_secret(std::string_view ciphertext,
                                  std::string_view machine_id) {
    if (ciphertext.empty() || machine_id.empty()) {
        return {};
    }
    const auto raw = base64_decode(ciphertext, false);
    if (!raw || raw->size() <= 16) {
        return {};
    }
    const auto key = derive_key(machine_id, raw->data());
    if (!key) {
        return {};
    }
    const std::string_view token_text(
        reinterpret_cast<const char*>(raw->data() + 16), raw->size() - 16);
    if (token_text.starts_with("gAAAA")) {
        if (const auto plain = decrypt_fernet(token_text, *key)) {
            return *plain;
        }
        return {};
    }
    const Bytes token(raw->begin() + 16, raw->end());
    if (const auto plain = decrypt_xor(token, *key)) {
        return *plain;
    }
    return {};
}

}  // namespace ohmymeme
