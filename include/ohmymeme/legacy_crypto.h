#pragma once

#include <string>
#include <string_view>

namespace ohmymeme {

// Decodes a Python Fernet or XOR fallback secret for one machine identifier.
[[nodiscard]] std::string decrypt_legacy_secret(std::string_view ciphertext,
                                                std::string_view machine_id);

}  // namespace ohmymeme
