#include "ohmymeme/bridge_dispatcher.h"

#include <exception>
#include <utility>

namespace ohmymeme {
namespace {

using Json = nlohmann::json;

Json error_response(const Json& id, std::string_view code, std::string_view message) {
    return {
        {"id", id},
        {"ok", false},
        {"error", {{"code", code}, {"message", message}}},
    };
}

}  // namespace

void BridgeDispatcher::bind(std::string method, Handler handler) {
    handlers_.insert_or_assign(std::move(method), std::move(handler));
}

std::string BridgeDispatcher::dispatch(std::string_view request_text) const {
    Json request;
    try {
        request = Json::parse(request_text);
    } catch (const Json::exception&) {
        return error_response(nullptr, "invalid_request", "request is not valid JSON")
            .dump();
    }

    const Json id = request.is_object() && request.contains("id")
                        ? request.at("id")
                        : Json(nullptr);
    if (!request.is_object() || !request.contains("method") ||
        !request.at("method").is_string() || !request.contains("args") ||
        !request.at("args").is_array()) {
        return error_response(id, "invalid_request", "method and array args are required")
            .dump();
    }

    const auto method = request.at("method").get<std::string>();
    const auto handler = handlers_.find(method);
    if (handler == handlers_.end()) {
        return error_response(id, "method_not_found", "bridge method is not bound")
            .dump();
    }

    try {
        return Json{
            {"id", id},
            {"ok", true},
            {"result", handler->second(request.at("args"))},
        }
            .dump();
    } catch (const std::exception& error) {
        return error_response(id, "handler_error", error.what()).dump();
    } catch (...) {
        return error_response(id, "handler_error", "bridge handler failed").dump();
    }
}

}  // namespace ohmymeme
