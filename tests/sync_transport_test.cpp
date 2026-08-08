#include "ohmymeme/sync_transport.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

class LocalWebDavServer {
public:
    LocalWebDavServer() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            throw std::runtime_error("WSAStartup failed");
        }
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            WSACleanup();
            throw std::runtime_error("socket failed");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, SOMAXCONN) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("bind/listen failed");
        }
        int length = sizeof(address);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                        &length) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("getsockname failed");
        }
        port_ = ntohs(address.sin_port);
        directories_.push_back("/root");
        worker_ = std::thread([this] { run(); });
    }

    ~LocalWebDavServer() {
        stopping_ = true;
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        WSACleanup();
    }

    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/root";
    }

    int move_count() const { return move_count_.load(); }

private:
    static std::string status_text(int status) {
        switch (status) {
            case 200:
                return "OK";
            case 201:
                return "Created";
            case 204:
                return "No Content";
            case 207:
                return "Multi-Status";
            case 404:
                return "Not Found";
            case 405:
                return "Method Not Allowed";
            default:
                return "Error";
        }
    }

    static void send_all(SOCKET client, const std::string& bytes) {
        size_t sent = 0;
        while (sent < bytes.size()) {
            const auto count = send(
                client, bytes.data() + sent,
                static_cast<int>(bytes.size() - sent), 0);
            if (count <= 0) {
                return;
            }
            sent += static_cast<size_t>(count);
        }
    }

    static std::string header_value(const std::string& headers,
                                    const std::string& name) {
        const auto prefix = name + ":";
        std::istringstream lines(headers);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.size() < prefix.size()) {
                continue;
            }
            auto candidate = line.substr(0, prefix.size());
            auto expected = prefix;
            std::transform(candidate.begin(), candidate.end(),
                           candidate.begin(), ::tolower);
            std::transform(expected.begin(), expected.end(), expected.begin(),
                           ::tolower);
            if (candidate != expected) {
                continue;
            }
            auto value = line.substr(prefix.size());
            while (!value.empty() && value.front() == ' ') {
                value.erase(value.begin());
            }
            return value;
        }
        return {};
    }

    static std::string parent_path(const std::string& path) {
        const auto slash = path.find_last_of('/');
        return slash == std::string::npos ? std::string() : path.substr(0, slash);
    }

    bool directory_exists(const std::string& path) const {
        return std::find(directories_.begin(), directories_.end(), path) !=
               directories_.end();
    }

    void respond(SOCKET client, int status, const std::string& body = {},
                 const std::string& content_type = "application/octet-stream") {
        std::ostringstream response;
        response << "HTTP/1.1 " << status << ' ' << status_text(status)
                 << "\r\nContent-Length: " << body.size()
                 << "\r\nContent-Type: " << content_type
                 << "\r\nConnection: close\r\n\r\n"
                 << body;
        send_all(client, response.str());
    }

    void handle(SOCKET client) {
        std::string request;
        char buffer[4096];
        while (request.find("\r\n\r\n") == std::string::npos) {
            const auto count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) {
                return;
            }
            request.append(buffer, buffer + count);
        }
        const auto header_end = request.find("\r\n\r\n");
        const auto headers = request.substr(0, header_end + 2);
        std::istringstream first_line(request.substr(0, request.find("\r\n")));
        std::string method;
        std::string path;
        std::string version;
        first_line >> method >> path >> version;
        size_t content_length = 0;
        const auto length_value = header_value(headers, "Content-Length");
        if (!length_value.empty()) {
            content_length = static_cast<size_t>(std::stoull(length_value));
        }
        std::string body = request.substr(header_end + 4);
        while (body.size() < content_length) {
            const auto count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) {
                return;
            }
            body.append(buffer, buffer + count);
        }

        std::lock_guard lock(mutex_);
        if (method == "MKCOL") {
            if (directory_exists(path)) {
                respond(client, 405);
            } else if (!directory_exists(parent_path(path))) {
                respond(client, 404);
            } else {
                directories_.push_back(path);
                respond(client, 201);
            }
            return;
        }
        if (method == "PUT") {
            if (!directory_exists(parent_path(path))) {
                respond(client, 404);
            } else {
                files_[path] = body;
                respond(client, 201);
            }
            return;
        }
        if (method == "GET") {
            const auto found = files_.find(path);
            if (found == files_.end()) {
                respond(client, 404);
            } else {
                respond(client, 200, found->second);
            }
            return;
        }
        if (method == "HEAD") {
            respond(client,
                    files_.contains(path) || directory_exists(path) ? 200 : 404);
            return;
        }
        if (method == "DELETE") {
            respond(client, files_.erase(path) > 0 ? 204 : 404);
            return;
        }
        if (method == "MOVE") {
            auto destination = header_value(headers, "Destination");
            const auto root = destination.find("/root/");
            if (root != std::string::npos) {
                destination = destination.substr(root);
            }
            const auto found = files_.find(path);
            if (found == files_.end() || destination.empty()) {
                respond(client, 404);
            } else {
                files_[destination] = found->second;
                files_.erase(found);
                ++move_count_;
                respond(client, 201);
            }
            return;
        }
        if (method == "PROPFIND") {
            if (!files_.contains(path) && !directory_exists(path) &&
                !(path.ends_with('/') &&
                  directory_exists(path.substr(0, path.size() - 1)))) {
                respond(client, 404);
                return;
            }
            std::ostringstream xml;
            xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                << "<d:multistatus xmlns:d=\"DAV:\">";
            auto directory = path;
            while (directory.size() > 1 && directory.ends_with('/')) {
                directory.pop_back();
            }
            xml << "<d:response><d:href>" << directory << "/</d:href>"
                << "</d:response>";
            if (header_value(headers, "Depth") == "1") {
                for (const auto& [name, bytes] : files_) {
                    static_cast<void>(bytes);
                    if (parent_path(name) == directory) {
                        xml << "<d:response><d:href>" << name << "</d:href>"
                            << "</d:response>";
                    }
                }
            }
            xml << "</d:multistatus>";
            respond(client, 207, xml.str(), "application/xml");
            return;
        }
        respond(client, 405);
    }

    void run() {
        while (!stopping_) {
            const auto client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                break;
            }
            handle(client);
            closesocket(client);
        }
    }

    SOCKET listener_ = INVALID_SOCKET;
    unsigned short port_ = 0;
    std::atomic<bool> stopping_ = false;
    std::atomic_int move_count_ = 0;
    std::thread worker_;
    mutable std::mutex mutex_;
    std::vector<std::string> directories_;
    std::map<std::string, std::string> files_;
};

class LocalS3Server {
public:
    LocalS3Server() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            throw std::runtime_error("S3 WSAStartup failed");
        }
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            WSACleanup();
            throw std::runtime_error("S3 socket failed");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, SOMAXCONN) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("S3 bind/listen failed");
        }
        int length = sizeof(address);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                        &length) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("S3 getsockname failed");
        }
        port_ = ntohs(address.sin_port);
        worker_ = std::thread([this] { run(); });
    }

    ~LocalS3Server() {
        stopping_ = true;
        if (listener_ != INVALID_SOCKET) {
            shutdown(listener_, SD_BOTH);
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        WSACleanup();
    }

    std::string endpoint() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

private:
    static void set_socket_timeout(SOCKET socket_value) {
        const DWORD timeout = 3000;
        setsockopt(socket_value, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket_value, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    }

    static void send_all(SOCKET client, const std::string& bytes) {
        size_t sent = 0;
        while (sent < bytes.size()) {
            const auto count = send(
                client, bytes.data() + sent,
                static_cast<int>(bytes.size() - sent), 0);
            if (count <= 0) {
                return;
            }
            sent += static_cast<size_t>(count);
        }
    }

    static std::string header_value(const std::string& headers,
                                    const std::string& name) {
        auto expected = name;
        std::transform(expected.begin(), expected.end(), expected.begin(),
                       ::tolower);
        std::istringstream lines(headers);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const auto separator = line.find(':');
            if (separator == std::string::npos) {
                continue;
            }
            auto candidate = line.substr(0, separator);
            std::transform(candidate.begin(), candidate.end(),
                           candidate.begin(), ::tolower);
            if (candidate != expected) {
                continue;
            }
            auto value = line.substr(separator + 1);
            while (!value.empty() && value.front() == ' ') {
                value.erase(value.begin());
            }
            return value;
        }
        return {};
    }

    static std::string decode(const std::string& value) {
        std::string result;
        for (size_t index = 0; index < value.size(); ++index) {
            if (value[index] != '%' || index + 2 >= value.size()) {
                result.push_back(value[index]);
                continue;
            }
            const auto digit = [](char item) {
                if (item >= '0' && item <= '9') {
                    return item - '0';
                }
                item = static_cast<char>(std::toupper(
                    static_cast<unsigned char>(item)));
                return item >= 'A' && item <= 'F' ? item - 'A' + 10 : -1;
            };
            const auto high = digit(value[index + 1]);
            const auto low = digit(value[index + 2]);
            if (high < 0 || low < 0) {
                result.push_back(value[index]);
                continue;
            }
            result.push_back(static_cast<char>((high << 4) | low));
            index += 2;
        }
        return result;
    }

    static std::map<std::string, std::string> parse_query(
        const std::string& query) {
        std::map<std::string, std::string> result;
        std::stringstream stream(query);
        std::string part;
        while (std::getline(stream, part, '&')) {
            const auto separator = part.find('=');
            result[decode(part.substr(0, separator))] =
                separator == std::string::npos
                    ? std::string()
                    : decode(part.substr(separator + 1));
        }
        return result;
    }

    static std::string xml_escape(const std::string& value) {
        std::string result;
        for (const auto item : value) {
            switch (item) {
                case '&':
                    result += "&amp;";
                    break;
                case '<':
                    result += "&lt;";
                    break;
                case '>':
                    result += "&gt;";
                    break;
                default:
                    result.push_back(item);
                    break;
            }
        }
        return result;
    }

    static const char* status_text(int status) {
        switch (status) {
            case 200:
                return "OK";
            case 204:
                return "No Content";
            case 403:
                return "Forbidden";
            case 404:
                return "Not Found";
            default:
                return "Error";
        }
    }

    static void respond(SOCKET client, int status,
                        const std::string& body = {}) {
        std::ostringstream response;
        response << "HTTP/1.1 " << status << ' ' << status_text(status)
                 << "\r\nContent-Length: " << body.size()
                 << "\r\nContent-Type: application/xml"
                 << "\r\nConnection: close\r\n\r\n"
                 << body;
        send_all(client, response.str());
    }

    bool valid_signature(const std::string& method, const std::string& path,
                         const std::string& query,
                         const std::string& headers) const {
        const auto host = header_value(headers, "Host");
        const auto date = header_value(headers, "x-amz-date");
        const auto payload_hash =
            header_value(headers, "x-amz-content-sha256");
        const auto authorization = header_value(headers, "Authorization");
        if (host.empty() || date.empty() || payload_hash.empty() ||
            authorization.empty()) {
            return false;
        }
        const auto expected = ohmymeme::sign_aws_s3_request(
            method, path, query, {{"host", host}}, payload_hash, "us-east-1",
            "access", "secret", date);
        return authorization == expected.authorization;
    }

    void handle(SOCKET client) {
        std::string request;
        char buffer[4096];
        while (request.find("\r\n\r\n") == std::string::npos) {
            const auto count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) {
                return;
            }
            request.append(buffer, buffer + count);
        }
        const auto header_end = request.find("\r\n\r\n");
        const auto headers = request.substr(0, header_end + 2);
        std::istringstream first_line(request.substr(0, request.find("\r\n")));
        std::string method;
        std::string target;
        std::string version;
        first_line >> method >> target >> version;
        const auto query_begin = target.find('?');
        const auto path = target.substr(0, query_begin);
        const auto query = query_begin == std::string::npos
                               ? std::string()
                               : target.substr(query_begin + 1);
        if (!valid_signature(method, path, query, headers)) {
            respond(client, 403);
            return;
        }
        size_t content_length = 0;
        const auto length_value = header_value(headers, "Content-Length");
        if (!length_value.empty()) {
            content_length = static_cast<size_t>(std::stoull(length_value));
        }
        std::string body = request.substr(header_end + 4);
        while (body.size() < content_length) {
            const auto count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) {
                return;
            }
            body.append(buffer, buffer + count);
        }

        const auto decoded_path = decode(path);
        const std::string bucket_path = "/bucket";
        if (decoded_path != bucket_path &&
            !decoded_path.starts_with(bucket_path + "/")) {
            respond(client, 404);
            return;
        }
        auto key = decoded_path.substr(bucket_path.size());
        while (!key.empty() && key.front() == '/') {
            key.erase(key.begin());
        }
        const auto values = parse_query(query);
        std::lock_guard lock(mutex_);
        if (method == "PUT" && !key.empty()) {
            files_[key] = body;
            respond(client, 200);
            return;
        }
        if (method == "HEAD" && !key.empty()) {
            respond(client, files_.contains(key) ? 200 : 404);
            return;
        }
        if (method == "GET" && !key.empty()) {
            const auto found = files_.find(key);
            respond(client, found == files_.end() ? 404 : 200,
                    found == files_.end() ? std::string() : found->second);
            return;
        }
        if (method == "DELETE" && !key.empty()) {
            files_.erase(key);
            respond(client, 204);
            return;
        }
        if (method == "GET" && values.contains("list-type")) {
            const auto prefix = values.contains("prefix")
                                    ? values.at("prefix")
                                    : std::string();
            const auto continued = values.contains("continuation-token");
            bool has_match = false;
            for (const auto& [name, bytes] : files_) {
                static_cast<void>(bytes);
                has_match = has_match || name.starts_with(prefix);
            }
            std::ostringstream xml;
            xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                << "<ListBucketResult>";
            if (has_match && !continued) {
                xml << "<IsTruncated>true</IsTruncated>"
                    << "<NextContinuationToken>page-2</NextContinuationToken>";
            } else {
                xml << "<IsTruncated>false</IsTruncated>";
                for (const auto& [name, bytes] : files_) {
                    static_cast<void>(bytes);
                    if (name.starts_with(prefix)) {
                        xml << "<Contents><Key>" << xml_escape(name)
                            << "</Key></Contents>";
                    }
                }
            }
            xml << "</ListBucketResult>";
            respond(client, 200, xml.str());
            return;
        }
        respond(client, 404);
    }

    void run() {
        try {
            while (!stopping_) {
                const auto client = accept(listener_, nullptr, nullptr);
                if (client == INVALID_SOCKET) {
                    break;
                }
                set_socket_timeout(client);
                handle(client);
                closesocket(client);
            }
        } catch (const std::exception& error) {
            std::cerr << "local S3 server failed: " << error.what() << '\n';
        }
    }

    SOCKET listener_ = INVALID_SOCKET;
    unsigned short port_ = 0;
    std::atomic<bool> stopping_ = false;
    std::thread worker_;
    std::mutex mutex_;
    std::map<std::string, std::string> files_;
};

class LocalFtpServer {
public:
    LocalFtpServer() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            throw std::runtime_error("FTP WSAStartup failed");
        }
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            WSACleanup();
            throw std::runtime_error("FTP socket failed");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, SOMAXCONN) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("FTP bind/listen failed");
        }
        int length = sizeof(address);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                        &length) == SOCKET_ERROR) {
            closesocket(listener_);
            WSACleanup();
            throw std::runtime_error("FTP getsockname failed");
        }
        port_ = ntohs(address.sin_port);
        directories_.push_back("/");
        worker_ = std::thread([this] { run(); });
    }

    ~LocalFtpServer() {
        stopping_ = true;
        if (passive_listener_ != INVALID_SOCKET) {
            shutdown(passive_listener_, SD_BOTH);
            closesocket(passive_listener_);
            passive_listener_ = INVALID_SOCKET;
        }
        if (listener_ != INVALID_SOCKET) {
            shutdown(listener_, SD_BOTH);
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        WSACleanup();
    }

    unsigned short port() const { return port_; }

    int rename_count() const { return rename_count_.load(); }

private:
    static void send_all(SOCKET socket_value, const std::string& bytes) {
        size_t sent = 0;
        while (sent < bytes.size()) {
            const auto count = send(
                socket_value, bytes.data() + sent,
                static_cast<int>(bytes.size() - sent), 0);
            if (count <= 0) {
                return;
            }
            sent += static_cast<size_t>(count);
        }
    }

    static std::string normalize(std::string path) {
        std::replace(path.begin(), path.end(), '\\', '/');
        if (path.empty() || path.front() != '/') {
            path.insert(path.begin(), '/');
        }
        while (path.size() > 1 && path.ends_with('/')) {
            path.pop_back();
        }
        return path;
    }

    static std::string parent_path(const std::string& path) {
        const auto slash = path.find_last_of('/');
        if (slash == 0) {
            return "/";
        }
        return path.substr(0, slash);
    }

    static std::string file_name(const std::string& path) {
        const auto slash = path.find_last_of('/');
        return slash == std::string::npos ? path : path.substr(slash + 1);
    }

    std::string resolve(const std::string& path) const {
        if (path.empty()) {
            return cwd_;
        }
        if (path.front() == '/') {
            return normalize(path);
        }
        if (path == "..") {
            return parent_path(cwd_);
        }
        return normalize((cwd_ == "/" ? std::string() : cwd_) + "/" + path);
    }

    bool directory_exists(const std::string& path) const {
        return std::find(directories_.begin(), directories_.end(), path) !=
               directories_.end();
    }

    std::string read_line(SOCKET client) {
        std::string line;
        char value = 0;
        while (recv(client, &value, 1, 0) == 1) {
            if (value == '\n') {
                break;
            }
            if (value != '\r') {
                line.push_back(value);
            }
        }
        return line;
    }

    static void set_socket_timeout(SOCKET socket_value) {
        const DWORD timeout = 3000;
        setsockopt(socket_value, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket_value, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    }

    void reply(SOCKET client, const std::string& response) {
        send_all(client, response + "\r\n");
    }

    unsigned short open_passive_listener() {
        if (passive_listener_ != INVALID_SOCKET) {
            closesocket(passive_listener_);
        }
        passive_listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (passive_listener_ == INVALID_SOCKET ||
            bind(passive_listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(passive_listener_, 1) == SOCKET_ERROR) {
            throw std::runtime_error("FTP passive listener failed");
        }
        set_socket_timeout(passive_listener_);
        int length = sizeof(address);
        if (getsockname(passive_listener_, reinterpret_cast<sockaddr*>(&address),
                        &length) == SOCKET_ERROR) {
            throw std::runtime_error("FTP passive getsockname failed");
        }
        return ntohs(address.sin_port);
    }

    SOCKET accept_data() {
        const auto client = accept(passive_listener_, nullptr, nullptr);
        closesocket(passive_listener_);
        passive_listener_ = INVALID_SOCKET;
        if (client != INVALID_SOCKET) {
            set_socket_timeout(client);
        }
        return client;
    }

    void receive_file(SOCKET control, const std::string& path) {
        if (passive_listener_ == INVALID_SOCKET) {
            reply(control, "425 Use EPSV first");
            return;
        }
        reply(control, "150 Opening data connection");
        const auto data = accept_data();
        if (data == INVALID_SOCKET) {
            reply(control, "425 Data connection failed");
            return;
        }
        std::string bytes;
        char buffer[4096];
        int count = 0;
        while ((count = recv(data, buffer, sizeof(buffer), 0)) > 0) {
            bytes.append(buffer, buffer + count);
        }
        closesocket(data);
        files_[resolve(path)] = bytes;
        reply(control, "226 Transfer complete");
    }

    void send_file(SOCKET control, const std::string& path) {
        const auto found = files_.find(resolve(path));
        if (found == files_.end()) {
            reply(control, "550 File unavailable");
            return;
        }
        reply(control, "150 Opening data connection");
        const auto data = accept_data();
        if (data == INVALID_SOCKET) {
            reply(control, "425 Data connection failed");
            return;
        }
        send_all(data, found->second);
        shutdown(data, SD_SEND);
        closesocket(data);
        reply(control, "226 Transfer complete");
    }

    void send_listing(SOCKET control, const std::string& path) {
        const auto directory = resolve(path);
        if (!directory_exists(directory)) {
            reply(control, "550 Directory unavailable");
            return;
        }
        reply(control, "150 Opening data connection");
        const auto data = accept_data();
        if (data == INVALID_SOCKET) {
            reply(control, "425 Data connection failed");
            return;
        }
        std::string listing;
        for (const auto& [name, bytes] : files_) {
            static_cast<void>(bytes);
            if (parent_path(name) == directory) {
                listing += file_name(name) + "\r\n";
            }
        }
        send_all(data, listing);
        shutdown(data, SD_SEND);
        closesocket(data);
        reply(control, "226 Transfer complete");
    }

    void handle(SOCKET client) {
        cwd_ = "/";
        reply(client, "220 Local FTP ready");
        while (true) {
            const auto line = read_line(client);
            if (line.empty()) {
                break;
            }
            const auto separator = line.find(' ');
            auto command = line.substr(0, separator);
            std::transform(command.begin(), command.end(), command.begin(),
                           ::toupper);
            const auto argument = separator == std::string::npos
                                      ? std::string()
                                      : line.substr(separator + 1);
            if (command == "USER") {
                reply(client, "331 Password required");
            } else if (command == "PASS") {
                reply(client, "230 Logged in");
            } else if (command == "SYST") {
                reply(client, "215 UNIX Type: L8");
            } else if (command == "FEAT") {
                reply(client, "211 No features");
            } else if (command == "OPTS" || command == "CLNT" ||
                       command == "TYPE" || command == "NOOP") {
                reply(client, "200 Command okay");
            } else if (command == "PWD") {
                reply(client, "257 \"" + cwd_ + "\"");
            } else if (command == "CWD") {
                const auto target = resolve(argument);
                if (directory_exists(target)) {
                    cwd_ = target;
                    reply(client, "250 Directory changed");
                } else {
                    reply(client, "550 Directory unavailable");
                }
            } else if (command == "MKD") {
                const auto target = resolve(argument);
                if (!directory_exists(target)) {
                    directories_.push_back(target);
                }
                reply(client, "257 \"" + target + "\" created");
            } else if (command == "EPSV") {
                const auto passive_port = open_passive_listener();
                reply(client, "229 Entering Extended Passive Mode (|||" +
                                  std::to_string(passive_port) + "|)");
            } else if (command == "SIZE") {
                const auto found = files_.find(resolve(argument));
                if (found == files_.end()) {
                    reply(client, "550 File unavailable");
                } else {
                    reply(client,
                          "213 " + std::to_string(found->second.size()));
                }
            } else if (command == "STOR") {
                receive_file(client, argument);
            } else if (command == "RETR") {
                send_file(client, argument);
            } else if (command == "NLST") {
                send_listing(client, argument.empty() ? cwd_ : argument);
            } else if (command == "DELE") {
                const auto target = resolve(argument);
                const auto erased = files_.erase(target);
                reply(client, erased > 0 ? "250 File deleted"
                                         : "550 File unavailable");
            } else if (command == "RNFR") {
                rename_from_ = resolve(argument);
                reply(client, files_.contains(rename_from_)
                                  ? "350 Ready for destination"
                                  : "550 File unavailable");
            } else if (command == "RNTO") {
                const auto target = resolve(argument);
                const auto found = files_.find(rename_from_);
                if (found == files_.end()) {
                    reply(client, "550 File unavailable");
                } else {
                    files_[target] = found->second;
                    files_.erase(found);
                    ++rename_count_;
                    reply(client, "250 Rename successful");
                }
                rename_from_.clear();
            } else if (command == "QUIT") {
                reply(client, "221 Goodbye");
                break;
            } else {
                reply(client, "502 Command not implemented");
            }
        }
    }

    void run() {
        try {
            while (!stopping_) {
                const auto client = accept(listener_, nullptr, nullptr);
                if (client == INVALID_SOCKET) {
                    break;
                }
                set_socket_timeout(client);
                handle(client);
                closesocket(client);
            }
        } catch (const std::exception& error) {
            std::cerr << "local FTP server failed: " << error.what() << '\n';
        }
    }

    SOCKET listener_ = INVALID_SOCKET;
    SOCKET passive_listener_ = INVALID_SOCKET;
    unsigned short port_ = 0;
    std::atomic<bool> stopping_ = false;
    std::atomic_int rename_count_ = 0;
    std::thread worker_;
    std::string cwd_ = "/";
    std::string rename_from_;
    std::vector<std::string> directories_;
    std::map<std::string, std::string> files_;
};

}  // namespace

int run_test() {
    const std::string empty_sha256 =
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const auto signature = ohmymeme::sign_aws_s3_request(
        "GET", "/test.txt", "",
        {{"Host", "examplebucket.s3.amazonaws.com"},
         {"Range", "bytes=0-9"}},
        empty_sha256, "us-east-1", "AKIAIOSFODNN7EXAMPLE",
        "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        "20130524T000000Z");
    const std::string expected_authorization =
        "AWS4-HMAC-SHA256 "
        "Credential=AKIAIOSFODNN7EXAMPLE/20130524/us-east-1/s3/aws4_request,"
        "SignedHeaders=host;range;x-amz-content-sha256;x-amz-date,"
        "Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41";
    if (signature.authorization != expected_authorization) {
        return 20;
    }

    LocalFtpServer ftp_server;
    const auto ftp = ohmymeme::create_sync_transport(
        {{"sync_type", "ftp"},
         {"ftp_host", "127.0.0.1"},
         {"ftp_port", ftp_server.port()},
         {"ftp_user", "user"},
         {"ftp_password", "pass"},
         {"ftp_timeout", 3}});
    if (!ftp) {
        return 1;
    }
    ftp->connect();
    ftp->ensure_directory("/sync/memes");
    const std::vector<unsigned char> ftp_payload = {9, 8, 7, 0, 6};
    const std::vector<unsigned char> empty_payload;
    const std::string unicode_ftp_path = "/sync/memes/hello 世界.bin";
    ftp->write("/sync/memes/ftp.bin", ftp_payload);
    ftp->write("/sync/memes/empty.bin", empty_payload);
    ftp->write(unicode_ftp_path, ftp_payload);
    const auto ftp_exists = ftp->exists("/sync/memes/ftp.bin");
    const auto ftp_download = ftp->read("/sync/memes/ftp.bin");
    const auto ftp_empty_exists = ftp->exists("/sync/memes/empty.bin");
    const auto ftp_empty_download = ftp->read("/sync/memes/empty.bin");
    const auto ftp_unicode_exists = ftp->exists(unicode_ftp_path);
    const auto ftp_unicode_download = ftp->read(unicode_ftp_path);
    const auto ftp_missing_exists = ftp->exists("/sync/memes/missing.bin");
    if (!ftp_exists || ftp_download != ftp_payload || !ftp_empty_exists ||
        !ftp_empty_download.empty() || !ftp_unicode_exists ||
        ftp_unicode_download != ftp_payload || ftp_missing_exists) {
        std::cerr << "FTP round trip failed: exists=" << ftp_exists
                  << ", expected_size=" << ftp_payload.size()
                  << ", actual_size=" << ftp_download.size() << '\n';
        return 2;
    }
    const std::vector<unsigned char> ftp_manifest = {'{', '}', '\n'};
    ftp->write_atomic("/sync/meme-index.json", ftp_manifest, {});
    if (ftp_server.rename_count() != 1 ||
        ftp->read("/sync/meme-index.json") != ftp_manifest) {
        return 21;
    }
    std::atomic_int ftp_cancel_checks = 0;
    bool ftp_cancelled = false;
    try {
        ftp->write_cancellable(
            "/sync/memes/cancel.bin",
            std::vector<unsigned char>(1024 * 1024, 7),
            [&] { return ++ftp_cancel_checks >= 2; });
    } catch (const ohmymeme::SyncCancelledError&) {
        ftp_cancelled = true;
    }
    if (!ftp_cancelled || ftp_cancel_checks < 2) {
        return 22;
    }
    const auto ftp_files = ftp->list("/sync/memes");
    if (ftp_files.size() != 3 ||
        std::find(ftp_files.begin(), ftp_files.end(), "ftp.bin") ==
            ftp_files.end() ||
        std::find(ftp_files.begin(), ftp_files.end(), "empty.bin") ==
            ftp_files.end() ||
        std::find(ftp_files.begin(), ftp_files.end(), "hello 世界.bin") ==
            ftp_files.end()) {
        std::cerr << "FTP listing failed: count=" << ftp_files.size();
        if (!ftp_files.empty()) {
            std::cerr << ", first=" << ftp_files.front();
        }
        std::cerr << '\n';
        return 3;
    }
    const auto ftp_removed = ftp->remove("/sync/memes/ftp.bin");
    const auto ftp_empty_removed = ftp->remove("/sync/memes/empty.bin");
    const auto ftp_unicode_removed = ftp->remove(unicode_ftp_path);
    const auto ftp_exists_after_remove = ftp->exists("/sync/memes/ftp.bin");
    if (!ftp_removed || !ftp_empty_removed || !ftp_unicode_removed ||
        ftp_exists_after_remove || ftp->exists("/sync/memes/empty.bin") ||
        ftp->exists(unicode_ftp_path)) {
        std::cerr << "FTP delete failed: removed=" << ftp_removed
                  << ", exists_after_remove=" << ftp_exists_after_remove
                  << '\n';
        return 4;
    }
    ftp->close();

    LocalS3Server s3_server;
    const auto s3 = ohmymeme::create_sync_transport(
        {{"sync_type", "s3"},
         {"s3_endpoint", s3_server.endpoint()},
         {"s3_region", "us-east-1"},
         {"s3_bucket", "bucket"},
         {"s3_access_key", "access"},
         {"s3_secret_key", "secret"},
         {"s3_path", "base"}});
    if (!s3) {
        return 30;
    }
    s3->connect();
    s3->test_connection();
    s3->ensure_directory("/sync/memes");
    const std::vector<unsigned char> s3_payload = {4, 3, 2, 1, 0};
    const std::string s3_path = "/sync/memes/s3 file.bin";
    s3->write(s3_path, s3_payload);
    if (!s3->exists(s3_path) || s3->read(s3_path) != s3_payload) {
        return 31;
    }
    const std::vector<unsigned char> s3_manifest = {'{', '}', '\n'};
    s3->write_atomic("/sync/meme-index.json", s3_manifest, {});
    if (s3->read("/sync/meme-index.json") != s3_manifest) {
        return 35;
    }
    const auto s3_files = s3->list("/sync/memes");
    if (s3_files.size() != 1 || s3_files.at(0) != "s3 file.bin") {
        return 32;
    }
    if (!s3->remove(s3_path) || s3->exists(s3_path)) {
        return 33;
    }
    s3->close();

    const auto r2 = ohmymeme::create_sync_transport(
        {{"sync_type", "r2"},
         {"r2_account_id", "account"},
         {"r2_access_key_id", "access"},
         {"r2_secret_access_key", "secret"},
         {"r2_bucket", "bucket"},
         {"r2_path", "base"}});
    if (!r2) {
        return 34;
    }
    r2->close();

    LocalWebDavServer server;
    const auto webdav = ohmymeme::create_sync_transport(
        {{"sync_type", "webdav"},
         {"webdav_url", server.url()},
         {"webdav_user", "user"},
         {"webdav_password", "pass"},
         {"webdav_timeout", 5}});
    if (!webdav) {
        return 5;
    }
    webdav->connect();
    webdav->test_connection();
    webdav->ensure_directory("/sync/memes");
    const std::string filename = "hello 世界.png";
    const std::vector<unsigned char> payload = {0, 1, 2, 3, 255};
    const auto remote_path = "/sync/memes/" + filename;
    webdav->write(remote_path, payload);
    if (!webdav->exists(remote_path) || webdav->read(remote_path) != payload) {
        return 3;
    }
    const std::vector<unsigned char> webdav_manifest = {'{', '}', '\n'};
    webdav->write_atomic("/sync/meme-index.json", webdav_manifest, {});
    if (server.move_count() != 1 ||
        webdav->read("/sync/meme-index.json") != webdav_manifest) {
        return 7;
    }
    std::atomic_int webdav_cancel_checks = 0;
    bool webdav_cancelled = false;
    try {
        webdav->write_cancellable(
            "/sync/memes/cancel.bin",
            std::vector<unsigned char>(1024 * 1024, 9),
            [&] { return ++webdav_cancel_checks >= 2; });
    } catch (const ohmymeme::SyncCancelledError&) {
        webdav_cancelled = true;
    }
    if (!webdav_cancelled || webdav_cancel_checks < 2) {
        return 8;
    }
    const auto files = webdav->list("/sync/memes");
    if (files.size() != 1 || files.at(0) != filename) {
        return 4;
    }
    if (!webdav->remove(remote_path) || webdav->exists(remote_path)) {
        return 5;
    }
    webdav->close();

    bool rejected = false;
    try {
        static_cast<void>(ohmymeme::create_sync_transport(
            {{"sync_type", "webdav"}, {"webdav_url", "file:///bad"}}));
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    if (!rejected) {
        return 6;
    }

    return 0;
}

int main() {
    try {
        return run_test();
    } catch (const std::exception& error) {
        std::cerr << "sync_transport_test failed: " << error.what() << '\n';
        return 100;
    } catch (...) {
        std::cerr << "sync_transport_test failed with an unknown error\n";
        return 101;
    }
}
