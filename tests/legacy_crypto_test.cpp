#include "ohmymeme/legacy_crypto.h"

#include <string>

int main() {
    constexpr auto machine_id = "fixture-machine";
    constexpr auto plaintext = "native-secret";
    constexpr auto fernet =
        "AAECAwQFBgcICQoLDA0OD2dBQUFBQUJxY1hHNkFBRUNBd1FGQmdjSUNRb0xEQTBPRC"
        "1LejZLbko1RUt2ekxTSVJIdmZIY1pLTE1mcnA1UXRNd2NGNGpiS3pmeEZaQVU4MX"
        "FDd1g1QnZQWHBQdVNucEJRPT0=";
    constexpr auto xor_cipher = "AAECAwQFBgcICQoLDA0ODxsgGl4nJ18GNjccVDo=";

    if (ohmymeme::decrypt_legacy_secret(fernet, machine_id) != plaintext) {
        return 1;
    }
    if (!ohmymeme::decrypt_legacy_secret(fernet, "different-machine").empty()) {
        return 5;
    }
    if (ohmymeme::decrypt_legacy_secret(xor_cipher, machine_id) != plaintext) {
        return 2;
    }
    if (!ohmymeme::decrypt_legacy_secret("not-valid-base64", machine_id).empty()) {
        return 3;
    }
    if (!ohmymeme::decrypt_legacy_secret("", machine_id).empty()) {
        return 4;
    }
    return 0;
}
