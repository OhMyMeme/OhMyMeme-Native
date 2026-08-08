#include "ohmymeme/loopback_http_server.h"

#include "ohmymeme/database.h"
#include "ohmymeme/import_service.h"
#include "ohmymeme/manifest.h"
#include "ohmymeme/thumbnail.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <map>
#include <iomanip>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace ohmymeme {
namespace {

constexpr std::uintptr_t kInvalidSocket =
    static_cast<std::uintptr_t>(INVALID_SOCKET);

void send_all(SOCKET socket_handle, std::string_view data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int chunk = send(socket_handle, data.data() + sent,
                               static_cast<int>(data.size() - sent), 0);
        if (chunk <= 0) {
            return;
        }
        sent += static_cast<std::size_t>(chunk);
    }
}

std::string content_type(const std::filesystem::path& path) {
    auto extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char value) {
                       return static_cast<char>(std::tolower(value));
                   });
    if (extension == ".html") {
        return "text/html; charset=utf-8";
    }
    if (extension == ".css") {
        return "text/css; charset=utf-8";
    }
    if (extension == ".js") {
        return "text/javascript; charset=utf-8";
    }
    if (extension == ".png") {
        return "image/png";
    }
    if (extension == ".gif") {
        return "image/gif";
    }
    if (extension == ".webp") {
        return "image/webp";
    }
    if (extension == ".jpg" || extension == ".jpeg") {
        return "image/jpeg";
    }
    if (extension == ".bmp") {
        return "image/bmp";
    }
    if (extension == ".ico") {
        return "image/x-icon";
    }
    return "application/octet-stream";
}

std::string response(std::string_view status, std::string_view type,
                     std::string_view body) {
    return "HTTP/1.1 " + std::string(status) + "\r\nContent-Type: " +
           std::string(type) + "\r\nContent-Length: " +
           std::to_string(body.size()) +
           "\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n\r\n" +
           std::string(body);
}

bool unsafe_target(std::string_view target) {
    std::string lowered(target);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char value) {
                       return static_cast<char>(std::tolower(value));
                   });
    return lowered.find("..") != std::string::npos ||
           lowered.find("%2e") != std::string::npos ||
           lowered.find('\\') != std::string::npos ||
           lowered.find(':') != std::string::npos;
}

std::string random_token() {
    std::array<unsigned char, 32> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        throw std::runtime_error("failed to generate HTTP mutation token");
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto byte : bytes) {
        output << std::setw(2) << static_cast<unsigned int>(byte);
    }
    return output.str();
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return value;
}

bool parse_content_length(std::string_view value, std::size_t& result) {
    if (value.empty()) {
        return false;
    }
    std::size_t parsed = 0;
    for (const auto character : value) {
        if (character < '0' || character > '9') {
            return false;
        }
        const auto digit = static_cast<std::size_t>(character - '0');
        if (parsed > ((std::numeric_limits<std::size_t>::max)() - digit) / 10) {
            return false;
        }
        parsed = parsed * 10 + digit;
    }
    result = parsed;
    return true;
}

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t");
    const auto last = value.find_last_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    return value.substr(first, last - first + 1);
}

std::string url_decode(std::string_view value) {
    std::string result;
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] == '%' && index + 2 < value.size()) {
            const auto hex = std::string(value.substr(index + 1, 2));
            char* end = nullptr;
            const auto decoded = std::strtoul(hex.c_str(), &end, 16);
            if (end != hex.c_str() + 2) {
                return {};
            }
            result.push_back(static_cast<char>(decoded));
            index += 2;
        } else {
            result.push_back(value[index] == '+' ? ' ' : value[index]);
        }
    }
    return result;
}

std::vector<unsigned char> decode_base64(const std::string& encoded) {
    DWORD size = 0;
    if (!CryptStringToBinaryA(encoded.c_str(), static_cast<DWORD>(encoded.size()),
                              CRYPT_STRING_BASE64, nullptr, &size, nullptr,
                              nullptr)) {
        throw std::runtime_error("invalid upload base64");
    }
    std::vector<unsigned char> decoded(size);
    if (!CryptStringToBinaryA(encoded.c_str(), static_cast<DWORD>(encoded.size()),
                              CRYPT_STRING_BASE64, decoded.data(), &size,
                              nullptr, nullptr)) {
        throw std::runtime_error("invalid upload base64");
    }
    decoded.resize(size);
    return decoded;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

}  // namespace

LoopbackHttpServer::LoopbackHttpServer(std::filesystem::path webui_root)
    : webui_root_(std::move(webui_root)),
      database_(nullptr),
      mutation_token_(random_token()),
      listen_socket_(kInvalidSocket),
      active_client_socket_(kInvalidSocket),
      port_(0),
      running_(false),
      winsock_started_(false) {}

LoopbackHttpServer::LoopbackHttpServer(
    std::filesystem::path webui_root, Database* database,
    std::filesystem::path cache_directory,
    std::filesystem::path thumbnail_directory,
    std::filesystem::path manifest_path)
    : webui_root_(std::move(webui_root)),
      database_(database),
      cache_directory_(std::move(cache_directory)),
      thumbnail_directory_(std::move(thumbnail_directory)),
      manifest_path_(std::move(manifest_path)),
      mutation_token_(random_token()),
      listen_socket_(kInvalidSocket),
      active_client_socket_(kInvalidSocket),
      port_(0),
      running_(false),
      winsock_started_(false) {}

LoopbackHttpServer::~LoopbackHttpServer() {
    stop();
}

bool LoopbackHttpServer::start() {
    if (running_) {
        return true;
    }
    if (!std::filesystem::is_directory(webui_root_)) {
        return false;
    }

    WSADATA winsock_data{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0) {
        return false;
    }
    winsock_started_ = true;

    const SOCKET socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET) {
        stop();
        return false;
    }
    listen_socket_ = static_cast<std::uintptr_t>(socket_handle);

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(socket_handle, reinterpret_cast<sockaddr*>(&address),
             sizeof(address)) == SOCKET_ERROR ||
        listen(socket_handle, SOMAXCONN) == SOCKET_ERROR) {
        stop();
        return false;
    }

    int address_size = sizeof(address);
    if (getsockname(socket_handle, reinterpret_cast<sockaddr*>(&address),
                    &address_size) == SOCKET_ERROR) {
        stop();
        return false;
    }
    port_ = ntohs(address.sin_port);
    running_ = true;
    thread_ = std::jthread([this] { serve(); });
    return true;
}

void LoopbackHttpServer::stop() {
    running_ = false;
    if (listen_socket_ != kInvalidSocket) {
        const SOCKET socket_handle = static_cast<SOCKET>(listen_socket_);
        shutdown(socket_handle, SD_BOTH);
        closesocket(socket_handle);
        listen_socket_ = kInvalidSocket;
    }
    const auto active = active_client_socket_.exchange(kInvalidSocket);
    if (active != kInvalidSocket) {
        const SOCKET socket_handle = static_cast<SOCKET>(active);
        shutdown(socket_handle, SD_BOTH);
        closesocket(socket_handle);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    port_ = 0;
    if (winsock_started_) {
        WSACleanup();
        winsock_started_ = false;
    }
}

unsigned short LoopbackHttpServer::port() const {
    return port_;
}

const std::string& LoopbackHttpServer::mutation_token() const {
    return mutation_token_;
}

void LoopbackHttpServer::serve() {
    while (running_) {
        const SOCKET client =
            accept(static_cast<SOCKET>(listen_socket_), nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (!running_) {
                return;
            }
            continue;
        }
        active_client_socket_ = static_cast<std::uintptr_t>(client);
        try {
            handle_client(static_cast<std::uintptr_t>(client));
        } catch (const std::exception&) {
            send_all(client,
                     response("400 Bad Request", "text/plain", "Bad Request"));
        } catch (...) {
            send_all(client,
                     response("400 Bad Request", "text/plain", "Bad Request"));
        }
        const auto owned = active_client_socket_.exchange(kInvalidSocket);
        if (owned == static_cast<std::uintptr_t>(client)) {
            closesocket(client);
        }
    }
}

void LoopbackHttpServer::handle_client(std::uintptr_t client_socket) const {
    const SOCKET socket_handle = static_cast<SOCKET>(client_socket);
    std::string request_text;
    char buffer[4096];
    while (request_text.find("\r\n\r\n") == std::string::npos &&
           request_text.size() < 16384) {
        const int received = recv(socket_handle, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            return;
        }
        request_text.append(buffer, static_cast<std::size_t>(received));
    }

    const auto line_end = request_text.find("\r\n");
    if (line_end == std::string::npos) {
        send_all(socket_handle,
                 response("400 Bad Request", "text/plain", "Bad Request"));
        return;
    }
    std::istringstream first_line(request_text.substr(0, line_end));
    std::string method;
    std::string target;
    std::string version;
    first_line >> method >> target >> version;
    if (target.empty() || target.front() != '/' || unsafe_target(target)) {
        send_all(socket_handle,
                 response("403 Forbidden", "text/plain", "Forbidden"));
        return;
    }

    const auto query = target.find('?');
    if (query != std::string::npos) {
        target.resize(query);
    }
    const auto header_end = request_text.find("\r\n\r\n");
    std::map<std::string, std::string> headers;
    std::istringstream header_stream(
        request_text.substr(line_end + 2, header_end - line_end - 2));
    std::string header_line;
    while (std::getline(header_stream, header_line)) {
        if (!header_line.empty() && header_line.back() == '\r') {
            header_line.pop_back();
        }
        const auto separator = header_line.find(':');
        if (separator != std::string::npos) {
            const auto name = lower(trim(header_line.substr(0, separator)));
            const auto value = trim(header_line.substr(separator + 1));
            if (headers.contains(name) && name == "content-length") {
                send_all(socket_handle,
                         response("400 Bad Request", "text/plain",
                                  "Bad Request"));
                return;
            }
            headers[name] = value;
        }
    }
    std::size_t content_length = 0;
    if (headers.contains("content-length")) {
        if (!parse_content_length(headers.at("content-length"), content_length)) {
            send_all(socket_handle,
                     response("400 Bad Request", "text/plain", "Bad Request"));
            return;
        }
        if (content_length > 64U * 1024U * 1024U) {
            send_all(socket_handle,
                     response("413 Payload Too Large", "text/plain", "Too Large"));
            return;
        }
    }
    const auto body_start = header_end + 4;
    while (request_text.size() - body_start < content_length) {
        const int received = recv(socket_handle, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            return;
        }
        request_text.append(buffer, static_cast<std::size_t>(received));
    }
    const auto body = request_text.substr(body_start, content_length);

    if (target == "/api/upload/") {
        if (method != "POST") {
            send_all(socket_handle, response("405 Method Not Allowed", "text/plain",
                                             "Method Not Allowed"));
            return;
        }
        const auto expected_origin =
            "http://127.0.0.1:" + std::to_string(port_);
        if (database_ == nullptr || headers["origin"] != expected_origin ||
            headers["x-ohmymeme-token"] != mutation_token_) {
            send_all(socket_handle,
                     response("403 Forbidden", "text/plain", "Forbidden"));
            return;
        }
        try {
            const auto request = nlohmann::json::parse(body);
            if (!request.contains("files") || !request.at("files").is_array()) {
                throw std::runtime_error("files array is required");
            }
            const auto upload_root = cache_directory_ / L".native-upload";
            std::filesystem::create_directories(upload_root);
            std::vector<ImportRecord> records;
            std::size_t index = 0;
            for (const auto& file : request.at("files")) {
                const auto name = file.at("name").get<std::string>();
                const auto bytes = decode_base64(file.at("data").get<std::string>());
                const auto path = upload_root /
                                  (std::to_string(GetTickCount64()) + "-" +
                                   std::to_string(index++) + ".upload");
                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                output.write(reinterpret_cast<const char*>(bytes.data()),
                             static_cast<std::streamsize>(bytes.size()));
                output.close();
                records.push_back({path, std::filesystem::path(name).stem().string()});
            }
            const auto result = import_meme_files(*database_, cache_directory_, records);
            if (result.value("imported", 0) > 0 && !manifest_path_.empty()) {
                build_manifest(*database_, cache_directory_, manifest_path_);
            }
            std::error_code error;
            std::filesystem::remove_all(upload_root, error);
            send_all(socket_handle,
                     response("200 OK", "application/json",
                              nlohmann::json{{"ok", true}}.dump()));
        } catch (const std::exception& error) {
            std::error_code cleanup_error;
            std::filesystem::remove_all(cache_directory_ / L".native-upload",
                                        cleanup_error);
            send_all(socket_handle,
                     response("500 Internal Server Error", "application/json",
                              nlohmann::json{{"ok", false},
                                             {"error", error.what()}}
                                  .dump()));
        }
        return;
    }
    if (method != "GET") {
        send_all(socket_handle, response("405 Method Not Allowed", "text/plain",
                                         "Method Not Allowed"));
        return;
    }

    const std::string original_prefix = "/api/original/";
    const std::string thumb_prefix = "/api/thumb/";
    if (target.starts_with(original_prefix) || target.starts_with(thumb_prefix)) {
        if (database_ == nullptr) {
            send_all(socket_handle,
                     response("404 Not Found", "text/plain", "Not Found"));
            return;
        }
        const auto& prefix = target.starts_with(original_prefix) ? original_prefix
                                                                 : thumb_prefix;
        const auto remainder = target.substr(prefix.size());
        const auto slash = remainder.find('/');
        if (slash == std::string::npos) {
            send_all(socket_handle,
                     response("404 Not Found", "text/plain", "Not Found"));
            return;
        }
        try {
            const auto id = std::stoll(remainder.substr(0, slash));
            const auto filename = url_decode(remainder.substr(slash + 1));
            const auto row = database_->get_by_id(id);
            if (row.is_null() || row.at("filename") != filename) {
                throw std::runtime_error("not found");
            }
            auto path = cache_directory_ / filename;
            if (prefix == thumb_prefix) {
                const auto thumbnail =
                    thumbnail_directory_ /
                    (std::to_string(id) + "_150.png");
                if (!ensure_thumbnail(path, thumbnail, 150)) {
                    throw std::runtime_error("thumbnail failed");
                }
                path = thumbnail;
            }
            const auto file_body = read_file(path);
            if (file_body.empty() && std::filesystem::file_size(path) != 0) {
                throw std::runtime_error("not found");
            }
            send_all(socket_handle,
                     response("200 OK", content_type(path), file_body));
        } catch (...) {
            send_all(socket_handle,
                     response("404 Not Found", "text/plain", "Not Found"));
        }
        return;
    }

    std::filesystem::path relative;
    if (target == "/") {
        relative = L"index.html";
    } else if (target == "/settings/") {
        relative = L"settings.html";
    } else {
        relative = std::filesystem::path(target.substr(1));
    }
    const auto path = webui_root_ / relative;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        send_all(socket_handle,
                 response("404 Not Found", "text/plain", "Not Found"));
        return;
    }
    std::string file_body((std::istreambuf_iterator<char>(input)),
                          std::istreambuf_iterator<char>());
    if (target == "/") {
        const auto head = file_body.find("</head>");
        if (head != std::string::npos) {
            file_body.insert(head, "<script>window.__OHMYMEME_UPLOAD_TOKEN__='" +
                                       mutation_token_ + "';</script>");
        }
    }
    send_all(socket_handle, response("200 OK", content_type(path), file_body));
}

}  // namespace ohmymeme
