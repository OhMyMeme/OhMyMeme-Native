#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ohmymeme {

class BridgeDispatcher {
public:
    using Json = nlohmann::json;
    using Handler = std::function<Json(const Json&)>;

    void bind(std::string method, Handler handler);
    [[nodiscard]] std::string dispatch(std::string_view request) const;

private:
    std::unordered_map<std::string, Handler> handlers_;
};

}  // namespace ohmymeme
