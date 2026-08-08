#include "ohmymeme/product_metadata.h"

#include <string_view>

int main() {
    using namespace std::literals;

    if (ohmymeme::product::display_name != "OhMyMeme Native"sv) {
        return 1;
    }
    if (ohmymeme::product::internal_name != "OhMyMemeNative"sv) {
        return 2;
    }
    if (ohmymeme::product::version != "0.1.0-alpha.1"sv) {
        return 3;
    }
    if (ohmymeme::product::installer_app_id !=
        "{B22C04BC-5301-45C1-9236-E509F3B92081}"sv) {
        return 4;
    }
    return 0;
}
