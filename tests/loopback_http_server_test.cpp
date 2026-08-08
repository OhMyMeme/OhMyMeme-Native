#include "ohmymeme/loopback_http_server.h"
#include "ohmymeme/database.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <string>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <chrono>

namespace {

std::string request(unsigned short port, std::string_view target,
                    std::string_view method = "GET",
                    std::string_view headers = {},
                    std::string_view body = {}) {
    SOCKET socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET) {
        return {};
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (connect(socket_handle, reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) == SOCKET_ERROR) {
        closesocket(socket_handle);
        return {};
    }

    const std::string message = std::string(method) + " " +
                                std::string(target) +
                                " HTTP/1.1\r\nHost: 127.0.0.1\r\n" +
                                std::string(headers) +
                                (body.empty() ? "" : "Content-Length: " +
                                     std::to_string(body.size()) + "\r\n") +
                                "Connection: close\r\n\r\n" + std::string(body);
    send(socket_handle, message.data(), static_cast<int>(message.size()), 0);

    std::string response;
    char buffer[4096];
    for (;;) {
        const int received = recv(socket_handle, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            break;
        }
        response.append(buffer, static_cast<std::size_t>(received));
    }
    closesocket(socket_handle);
    return response;
}

bool contains(std::string_view text, std::string_view part) {
    return text.find(part) != std::string_view::npos;
}

}  // namespace

int main() {
    const auto test_root = std::filesystem::temp_directory_path() /
                           "ohmymeme-native-http-test";
    std::error_code error;
    std::filesystem::remove_all(test_root, error);
    std::filesystem::create_directories(test_root / "cache");
    std::filesystem::copy_file(TEST_FIXTURE_ROOT L"/cache/a.png",
                               test_root / "cache" / "a.png");
    ohmymeme::Database database(test_root / "memes.db");
    const auto id = database.add_meme("a.png", "aaaa", 4, 3, 77,
                                      "image/png", "Alpha");
    ohmymeme::LoopbackHttpServer server(TEST_WEBUI_ROOT, &database,
                                        test_root / "cache",
                                        test_root / "thumbnails",
                                        test_root / "meme-index.json");
    if (!server.start() || server.port() == 0) {
        return 1;
    }

    const auto root = request(server.port(), "/");
    if (!contains(root, "HTTP/1.1 200 OK") ||
        !contains(root, "<title>OhMyMeme</title>")) {
        return 2;
    }

    const auto settings = request(server.port(), "/settings/");
    if (!contains(settings, "HTTP/1.1 200 OK") ||
        !contains(settings, "<html")) {
        return 3;
    }

    if (!contains(request(server.port(), "/missing.txt"),
                  "HTTP/1.1 404 Not Found")) {
        return 4;
    }
    if (!contains(request(server.port(), "/../PROJECT_PLAN.md"),
                  "HTTP/1.1 403 Forbidden")) {
        return 5;
    }
    if (!contains(request(server.port(), "/", "POST"),
                  "HTTP/1.1 405 Method Not Allowed")) {
        return 6;
    }
    if (!contains(request(server.port(), "/", "POST",
                          "Content-Length: nope\r\n"),
                  "HTTP/1.1 400 Bad Request")) {
        return 12;
    }

    const auto original = request(
        server.port(), "/api/original/" + std::to_string(id) + "/a.png");
    if (!contains(original, "HTTP/1.1 200 OK") ||
        !contains(original, "Content-Type: image/png")) {
        return 7;
    }
    if (!contains(request(server.port(), "/api/original/999/a.png"),
                  "HTTP/1.1 404 Not Found") ||
        !contains(request(server.port(),
                          "/api/original/" + std::to_string(id) + "/b.png"),
                  "HTTP/1.1 404 Not Found")) {
        return 8;
    }
    const auto thumbnail = request(
        server.port(), "/api/thumb/" + std::to_string(id) + "/a.png");
    if (!contains(thumbnail, "HTTP/1.1 200 OK") ||
        !contains(thumbnail, "Content-Type: image/png") ||
        !std::filesystem::is_regular_file(test_root / "thumbnails" /
                                          (std::to_string(id) + "_150.png"))) {
        return 11;
    }
    const std::string upload =
        R"({"files":[{"name":"new.png","data":"iVBORw0KGgoAAAANSUhEUgAAAAQAAAADCAYAAAC09K7GAAAAFElEQVR4nGP8z8DQwIAEmJA5WAUAShoBhWwOnBUAAAAASUVORK5CYII="}]})";
    if (!contains(request(server.port(), "/api/upload/", "POST",
                          "Content-Type: application/json\r\n", upload),
                  "HTTP/1.1 403 Forbidden")) {
        return 9;
    }
    const auto security_headers =
        "Content-Type: application/json\r\nOrigin: http://127.0.0.1:" +
        std::to_string(server.port()) + "\r\nX-OhMyMeme-Token: " +
        server.mutation_token() + "\r\n";
    const auto accepted = request(server.port(), "/api/upload/", "POST",
                                  security_headers, upload);
    if (!contains(accepted, "HTTP/1.1 200 OK") ||
        !contains(accepted, R"({"ok":true})") || database.count() != 2 ||
        !std::filesystem::is_regular_file(test_root / "meme-index.json")) {
        return 10;
    }

    SOCKET half_open = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (half_open == INVALID_SOCKET) {
        return 13;
    }
    sockaddr_in half_open_address{};
    half_open_address.sin_family = AF_INET;
    half_open_address.sin_port = htons(server.port());
    inet_pton(AF_INET, "127.0.0.1", &half_open_address.sin_addr);
    if (connect(half_open, reinterpret_cast<sockaddr*>(&half_open_address),
                sizeof(half_open_address)) == SOCKET_ERROR) {
        closesocket(half_open);
        return 14;
    }
    const std::string partial = "POST /api/upload/ HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    send(half_open, partial.data(), static_cast<int>(partial.size()), 0);
    const auto stop_started = std::chrono::steady_clock::now();
    server.stop();
    const auto stop_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stop_started);
    closesocket(half_open);
    if (stop_elapsed.count() > 2000) {
        return 15;
    }

    std::filesystem::remove_all(test_root, error);
    return 0;
}
