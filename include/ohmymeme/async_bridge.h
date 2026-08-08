#pragma once

#include <functional>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ohmymeme {

class BridgeDispatcher;

// Dispatches selected bridge methods off the caller thread.
class AsyncBridgeDispatcher {
public:
    using ResponseCallback = std::function<void(std::string)>;

    AsyncBridgeDispatcher(BridgeDispatcher& bridge,
                          std::set<std::string> async_methods,
                          std::size_t worker_count = 2,
                          std::size_t queue_limit = 64);
    ~AsyncBridgeDispatcher();

    AsyncBridgeDispatcher(const AsyncBridgeDispatcher&) = delete;
    AsyncBridgeDispatcher& operator=(const AsyncBridgeDispatcher&) = delete;

    // Stops accepting work and rejects requests that have not started.
    void stop();

    // Returns a bridge response through the callback on completion.
    void dispatch(std::string request, ResponseCallback respond);

private:
    struct PendingRequest {
        std::string request;
        ResponseCallback respond;
    };

    BridgeDispatcher& bridge_;
    std::set<std::string> async_methods_;
    std::mutex workers_mutex_;
    std::condition_variable workers_condition_;
    std::condition_variable queue_condition_;
    std::deque<PendingRequest> queue_;
    std::vector<std::jthread> workers_;
    std::size_t queue_limit_;
    bool stopping_ = false;
};

}  // namespace ohmymeme
