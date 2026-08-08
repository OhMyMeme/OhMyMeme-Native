#include "ohmymeme/bridge_dispatcher.h"

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>

namespace {

using Json = nlohmann::json;

int require(bool condition, int code) {
    return condition ? 0 : code;
}

}  // namespace

int main() {
    ohmymeme::BridgeDispatcher dispatcher;
    dispatcher.bind("echo", [](const Json& args) { return args; });
    dispatcher.bind("explode", [](const Json&) -> Json {
        throw std::runtime_error("failure detail");
    });

    const auto success = Json::parse(dispatcher.dispatch(
        R"({"id":7,"method":"echo","args":["value",3]})"));
    if (const auto code = require(success["id"] == 7, 1); code != 0) {
        return code;
    }
    if (const auto code = require(success["ok"] == true, 2); code != 0) {
        return code;
    }
    if (const auto code = require(success["result"] == Json({"value", 3}), 3);
        code != 0) {
        return code;
    }

    const auto unknown = Json::parse(dispatcher.dispatch(
        R"({"id":"request-2","method":"missing","args":[]})"));
    if (const auto code = require(unknown["id"] == "request-2", 4); code != 0) {
        return code;
    }
    if (const auto code = require(unknown["ok"] == false, 5); code != 0) {
        return code;
    }
    if (const auto code = require(
            unknown["error"]["code"] == "method_not_found", 6);
        code != 0) {
        return code;
    }

    const auto malformed = Json::parse(dispatcher.dispatch("not json"));
    if (const auto code = require(malformed["id"].is_null(), 7); code != 0) {
        return code;
    }
    if (const auto code = require(
            malformed["error"]["code"] == "invalid_request", 8);
        code != 0) {
        return code;
    }

    const auto bad_args = Json::parse(dispatcher.dispatch(
        R"({"id":9,"method":"echo","args":{"not":"an array"}})"));
    if (const auto code = require(
            bad_args["error"]["code"] == "invalid_request", 9);
        code != 0) {
        return code;
    }

    const auto failure = Json::parse(dispatcher.dispatch(
        R"({"id":10,"method":"explode","args":[]})"));
    if (const auto code = require(
            failure["error"]["code"] == "handler_error", 10);
        code != 0) {
        return code;
    }
    if (const auto code = require(
            failure["error"]["message"] == "failure detail", 11);
        code != 0) {
        return code;
    }
    return 0;
}
