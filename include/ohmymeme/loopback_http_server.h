#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <thread>
#include <string>

namespace ohmymeme {

class Database;

class LoopbackHttpServer {
public:
    explicit LoopbackHttpServer(std::filesystem::path webui_root);
    LoopbackHttpServer(std::filesystem::path webui_root, Database* database,
                       std::filesystem::path cache_directory,
                       std::filesystem::path thumbnail_directory,
                       std::filesystem::path manifest_path = {});
    ~LoopbackHttpServer();

    LoopbackHttpServer(const LoopbackHttpServer&) = delete;
    LoopbackHttpServer& operator=(const LoopbackHttpServer&) = delete;

    [[nodiscard]] bool start();
    void stop();
    [[nodiscard]] unsigned short port() const;
    [[nodiscard]] const std::string& mutation_token() const;

private:
    void serve();
    void handle_client(std::uintptr_t client_socket) const;

    std::filesystem::path webui_root_;
    Database* database_;
    std::filesystem::path cache_directory_;
    std::filesystem::path thumbnail_directory_;
    std::filesystem::path manifest_path_;
    std::string mutation_token_;
    std::uintptr_t listen_socket_;
    std::atomic<std::uintptr_t> active_client_socket_;
    unsigned short port_;
    std::atomic_bool running_;
    std::jthread thread_;
    bool winsock_started_;
};

}  // namespace ohmymeme
