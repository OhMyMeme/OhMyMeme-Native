#include "ohmymeme/async_bridge.h"

#include "ohmymeme/bridge_dispatcher.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>

namespace {

std::string request(int id, const std::string& method) {
    return nlohmann::json{{"id", id},
                          {"method", method},
                          {"args", nlohmann::json::array()}}
        .dump();
}

}  // namespace

int main() {
    ohmymeme::BridgeDispatcher bridge;
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    std::atomic<bool> started = false;
    std::atomic<int> queued_calls = 0;

    bridge.bind("sync_push", [&](const auto&) {
        started = true;
        std::unique_lock lock(mutex);
        condition.wait(lock, [&] { return release; });
        return nlohmann::json{{"ok", true}, {"uploaded", 1}};
    });
    bridge.bind("get_sync_progress", [&](const auto&) {
        return nlohmann::json{{"status", "uploading"}, {"progress", 25}};
    });
    bridge.bind("sync_pull", [&](const auto&) {
        ++queued_calls;
        return nlohmann::json{{"ok", true}, {"downloaded", 1}};
    });
    bridge.bind("get_settings", [&](const auto&) {
        return nlohmann::json{{"ok", true}, {"responsive", true}};
    });

    auto dispatcher = std::make_unique<ohmymeme::AsyncBridgeDispatcher>(
        bridge, std::set<std::string>{"sync_push", "sync_pull", "run_auto_sync"},
        1, 1);
    std::promise<std::string> push_response;
    std::promise<std::string> progress_response;

    dispatcher->dispatch(request(1, "sync_push"),
                         [&](std::string response) {
                             push_response.set_value(std::move(response));
                         });
    for (int attempt = 0; attempt < 100 && !started; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!started) {
        return 1;
    }

    auto read_dispatcher = std::make_unique<ohmymeme::AsyncBridgeDispatcher>(
        bridge, std::set<std::string>{"get_settings"}, 1, 4);
    std::promise<std::string> read_response;
    read_dispatcher->dispatch(request(10, "get_settings"),
                              [&](std::string response) {
                                  read_response.set_value(std::move(response));
                              });
    auto read_future = read_response.get_future();
    if (read_future.wait_for(std::chrono::milliseconds(250)) !=
        std::future_status::ready) {
        return 10;
    }
    const auto read = nlohmann::json::parse(read_future.get());
    if (!read.at("ok") || !read.at("result").at("responsive")) {
        return 11;
    }
    read_dispatcher->stop();

    std::promise<std::string> queued_response;
    dispatcher->dispatch(request(3, "sync_pull"),
                         [&](std::string response) {
                             queued_response.set_value(std::move(response));
                         });

    dispatcher->stop();
    dispatcher->stop();

    auto queued_future = queued_response.get_future();
    if (queued_future.wait_for(std::chrono::milliseconds(250)) !=
        std::future_status::ready) {
        return 6;
    }
    const auto queued = nlohmann::json::parse(queued_future.get());
    if (queued.value("error", std::string()) !=
            "async_dispatcher_stopped" ||
        queued_calls != 0) {
        return 7;
    }

    dispatcher->dispatch(request(2, "get_sync_progress"),
                         [&](std::string response) {
                             progress_response.set_value(std::move(response));
                         });
    auto progress_future = progress_response.get_future();
    if (progress_future.wait_for(std::chrono::milliseconds(250)) !=
        std::future_status::ready) {
        return 2;
    }
    const auto progress = nlohmann::json::parse(progress_future.get());
    if (progress.value("error", std::string()) !=
        "async_dispatcher_stopped") {
        return 3;
    }

    auto destruction = std::async(
        std::launch::async,
        [owned = std::move(dispatcher)]() mutable { owned.reset(); });
    if (destruction.wait_for(std::chrono::milliseconds(100)) ==
        std::future_status::ready) {
        return 8;
    }

    {
        std::lock_guard lock(mutex);
        release = true;
    }
    condition.notify_all();
    auto push_future = push_response.get_future();
    if (push_future.wait_for(std::chrono::seconds(2)) !=
        std::future_status::ready) {
        return 4;
    }
    const auto pushed = nlohmann::json::parse(push_future.get());
    if (!pushed.at("ok") || !pushed.at("result").at("ok") ||
        pushed.at("result").at("uploaded") != 1) {
        return 5;
    }
    if (destruction.wait_for(std::chrono::seconds(2)) !=
        std::future_status::ready) {
        return 9;
    }
    destruction.get();
    return 0;
}
