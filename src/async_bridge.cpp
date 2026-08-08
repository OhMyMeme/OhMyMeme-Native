#include "ohmymeme/async_bridge.h"

#include "ohmymeme/bridge_dispatcher.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace ohmymeme {
namespace {

constexpr auto kStoppedResponse =
    R"({"ok":false,"error":"async_dispatcher_stopped"})";

void reject_stopped(AsyncBridgeDispatcher::ResponseCallback& respond) noexcept {
    try {
        respond(kStoppedResponse);
    } catch (...) {
    }
}

}  // namespace

AsyncBridgeDispatcher::AsyncBridgeDispatcher(
    BridgeDispatcher& bridge, std::set<std::string> async_methods,
    std::size_t worker_count, std::size_t queue_limit)
    : bridge_(bridge),
      async_methods_(std::move(async_methods)),
      queue_limit_((std::max)(std::size_t{1}, queue_limit)) {
    worker_count = (std::max)(std::size_t{1}, worker_count);
    workers_.reserve(worker_count);
    for (std::size_t index = 0; index < worker_count; ++index) {
        workers_.emplace_back([this](std::stop_token stop_token) {
            for (;;) {
                PendingRequest task;
                {
                    std::unique_lock lock(workers_mutex_);
                    workers_condition_.wait(lock, [&] {
                        return stopping_ || stop_token.stop_requested() ||
                               !queue_.empty();
                    });
                    if (queue_.empty()) {
                        if (stopping_ || stop_token.stop_requested()) {
                            return;
                        }
                        continue;
                    }
                    task = std::move(queue_.front());
                    queue_.pop_front();
                    queue_condition_.notify_one();
                }
                task.respond(bridge_.dispatch(task.request));
            }
        });
    }
}

AsyncBridgeDispatcher::~AsyncBridgeDispatcher() { stop(); }

void AsyncBridgeDispatcher::stop() {
    std::deque<PendingRequest> pending;
    {
        std::lock_guard lock(workers_mutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
        pending.swap(queue_);
    }
    workers_condition_.notify_all();
    queue_condition_.notify_all();
    for (auto& task : pending) {
        reject_stopped(task.respond);
    }
}

void AsyncBridgeDispatcher::dispatch(std::string request,
                                     ResponseCallback respond) {
    std::string method;
    try {
        method = nlohmann::json::parse(request).value("method", std::string());
    } catch (const nlohmann::json::exception&) {
    }
    std::unique_lock lock(workers_mutex_);
    if (stopping_) {
        lock.unlock();
        reject_stopped(respond);
        return;
    }
    if (!async_methods_.contains(method)) {
        lock.unlock();
        respond(bridge_.dispatch(request));
        return;
    }
    if (queue_.size() >= queue_limit_) {
        respond(R"({"ok":false,"error":"async_queue_full"})");
        return;
    }
    queue_.push_back(
        PendingRequest{std::move(request), std::move(respond)});
    lock.unlock();
    workers_condition_.notify_one();
}

}  // namespace ohmymeme
