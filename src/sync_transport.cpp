#include "ohmymeme/sync_transport.h"

#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <pugixml.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

namespace ohmymeme {
namespace {

struct CurlResponse {
    long status = 0;
    std::vector<unsigned char> body;
};

constexpr std::size_t kMaxTransportResponseBytes = 256ULL * 1024ULL * 1024ULL;

void initialize_curl() {
    static std::once_flag flag;
    std::call_once(flag, [] {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw std::runtime_error("curl initialization failed");
        }
    });
}

size_t append_bytes(char* data, size_t size, size_t count, void* context) {
    const auto length = size * count;
    auto& output = *static_cast<std::vector<unsigned char>*>(context);
    if (length > kMaxTransportResponseBytes -
                    (std::min)(output.size(), kMaxTransportResponseBytes)) {
        return 0;
    }
    output.insert(output.end(), data, data + length);
    return length;
}

struct UploadBuffer {
    const std::vector<unsigned char>* bytes = nullptr;
    size_t offset = 0;
};

size_t read_upload_bytes(char* destination, size_t size, size_t count,
                         void* context) {
    auto& upload = *static_cast<UploadBuffer*>(context);
    const auto capacity = size * count;
    if (!upload.bytes || capacity == 0 || upload.offset >= upload.bytes->size()) {
        return 0;
    }
    const auto remaining = upload.bytes->size() - upload.offset;
    const auto length = (std::min)(capacity, remaining);
    std::memcpy(destination, upload.bytes->data() + upload.offset, length);
    upload.offset += length;
    return length;
}

int transfer_progress(void* context, curl_off_t, curl_off_t, curl_off_t,
                      curl_off_t) {
    const auto& cancelled = *static_cast<const SyncCancelCallback*>(context);
    return cancelled && cancelled() ? 1 : 0;
}

int backend_transfer_progress(void* context, curl_off_t, curl_off_t,
                              curl_off_t, curl_off_t) {
    return *static_cast<const std::atomic_bool*>(context) ? 1 : 0;
}

void configure_cancellation(CURL* handle,
                            const SyncCancelCallback& cancelled) {
    if (!cancelled) {
        return;
    }
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, transfer_progress);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &cancelled);
}

void check_curl(CURLcode code, const char* operation);

void check_transfer(CURLcode code, const std::string& message,
                    const SyncCancelCallback& cancelled) {
    if (code == CURLE_ABORTED_BY_CALLBACK && cancelled) {
        throw SyncCancelledError();
    }
    check_curl(code, message.c_str());
}

std::string temporary_remote_path(const std::string& path) {
    static std::atomic_uint64_t sequence = 0;
    return path + ".ohmm-tmp-" + std::to_string(++sequence);
}

std::string trim_slashes(std::string value) {
    std::replace(value.begin(), value.end(), '\\', '/');
    while (!value.empty() && value.front() == '/') {
        value.erase(value.begin());
    }
    while (!value.empty() && value.back() == '/') {
        value.pop_back();
    }
    return value;
}

std::string encode_path(const std::string& path) {
    initialize_curl();
    CURL* handle = curl_easy_init();
    if (!handle) {
        throw std::runtime_error("curl handle creation failed");
    }
    std::string result;
    std::stringstream stream(path);
    std::string part;
    bool first = true;
    while (std::getline(stream, part, '/')) {
        if (!first) {
            result += '/';
        }
        first = false;
        char* escaped = curl_easy_escape(handle, part.c_str(),
                                         static_cast<int>(part.size()));
        if (!escaped) {
            curl_easy_cleanup(handle);
            throw std::runtime_error("path encoding failed");
        }
        result += escaped;
        curl_free(escaped);
    }
    curl_easy_cleanup(handle);
    return result;
}

std::string decode_path_component(const std::string& value) {
    initialize_curl();
    CURL* handle = curl_easy_init();
    if (!handle) {
        throw std::runtime_error("curl handle creation failed");
    }
    int length = 0;
    char* decoded = curl_easy_unescape(handle, value.c_str(),
                                       static_cast<int>(value.size()), &length);
    if (!decoded) {
        curl_easy_cleanup(handle);
        throw std::runtime_error("path decoding failed");
    }
    std::string result(decoded, decoded + length);
    curl_free(decoded);
    curl_easy_cleanup(handle);
    return result;
}

void check_curl(CURLcode code, const char* operation) {
    if (code != CURLE_OK) {
        throw std::runtime_error(std::string(operation) + ": " +
                                 curl_easy_strerror(code));
    }
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char item) {
                       return static_cast<char>(std::tolower(item));
                   });
    return value;
}

std::string normalize_header_value(const std::string& value) {
    std::string result;
    bool pending_space = false;
    for (const auto item : value) {
        if (std::isspace(static_cast<unsigned char>(item))) {
            pending_space = !result.empty();
            continue;
        }
        if (pending_space) {
            result.push_back(' ');
            pending_space = false;
        }
        result.push_back(item);
    }
    return result;
}

std::vector<unsigned char> sha256(const void* data, size_t size) {
    std::vector<unsigned char> digest(EVP_MAX_MD_SIZE);
    unsigned int length = 0;
    if (EVP_Digest(data, size, digest.data(), &length, EVP_sha256(), nullptr) !=
        1) {
        throw std::runtime_error("SHA-256 failed");
    }
    digest.resize(length);
    return digest;
}

std::vector<unsigned char> sha256(const std::string& value) {
    return sha256(value.data(), value.size());
}

std::vector<unsigned char> sha256(
    const std::vector<unsigned char>& value) {
    return sha256(value.data(), value.size());
}

std::vector<unsigned char> hmac_sha256(
    const std::vector<unsigned char>& key, const std::string& value) {
    std::vector<unsigned char> digest(EVP_MAX_MD_SIZE);
    unsigned int length = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(value.data()),
              value.size(), digest.data(), &length)) {
        throw std::runtime_error("HMAC-SHA256 failed");
    }
    digest.resize(length);
    return digest;
}

std::vector<unsigned char> hmac_sha256(const std::string& key,
                                       const std::string& value) {
    return hmac_sha256(
        std::vector<unsigned char>(key.begin(), key.end()), value);
}

std::string hex_lower(const std::vector<unsigned char>& bytes) {
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const auto value : bytes) {
        output << std::setw(2) << static_cast<int>(value);
    }
    return output.str();
}

std::string encode_component(const std::string& value) {
    initialize_curl();
    CURL* handle = curl_easy_init();
    if (!handle) {
        throw std::runtime_error("curl handle creation failed");
    }
    char* escaped = curl_easy_escape(handle, value.c_str(),
                                     static_cast<int>(value.size()));
    if (!escaped) {
        curl_easy_cleanup(handle);
        throw std::runtime_error("query encoding failed");
    }
    std::string result(escaped);
    curl_free(escaped);
    curl_easy_cleanup(handle);
    return result;
}

std::string canonical_query(
    const std::vector<std::pair<std::string, std::string>>& values) {
    std::vector<std::pair<std::string, std::string>> encoded;
    encoded.reserve(values.size());
    for (const auto& [name, value] : values) {
        encoded.emplace_back(encode_component(name), encode_component(value));
    }
    std::sort(encoded.begin(), encoded.end());
    std::string result;
    for (const auto& [name, value] : encoded) {
        if (!result.empty()) {
            result.push_back('&');
        }
        result += name + "=" + value;
    }
    return result;
}

std::string current_amz_date() {
    const auto now = std::chrono::system_clock::now();
    const auto value = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_s(&utc, &value);
    std::ostringstream output;
    output << std::put_time(&utc, "%Y%m%dT%H%M%SZ");
    return output.str();
}

struct HttpEndpoint {
    std::string origin;
    std::string host;
    std::string path;
};

HttpEndpoint parse_http_endpoint(std::string endpoint) {
    while (endpoint.ends_with('/')) {
        endpoint.pop_back();
    }
    const auto scheme_end = endpoint.find("://");
    if (scheme_end == std::string::npos) {
        throw std::invalid_argument("S3 endpoint must use http or https");
    }
    const auto scheme = lowercase(endpoint.substr(0, scheme_end));
    if (scheme != "http" && scheme != "https") {
        throw std::invalid_argument("S3 endpoint must use http or https");
    }
    const auto authority_begin = scheme_end + 3;
    const auto path_begin = endpoint.find('/', authority_begin);
    const auto authority = endpoint.substr(
        authority_begin, path_begin == std::string::npos
                             ? std::string::npos
                             : path_begin - authority_begin);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        endpoint.find('?', authority_begin) != std::string::npos ||
        endpoint.find('#', authority_begin) != std::string::npos) {
        throw std::invalid_argument("S3 endpoint is not valid");
    }
    return {endpoint.substr(0, authority_begin) + authority, authority,
            path_begin == std::string::npos
                ? std::string()
                : trim_slashes(endpoint.substr(path_begin))};
}

AwsSigV4Signature make_aws_s3_signature(
    const std::string& method, const std::string& canonical_uri,
    const std::string& canonical_query_value,
    const std::map<std::string, std::string>& headers,
    const std::string& payload_hash, const std::string& region,
    const std::string& access_key, const std::string& secret_key,
    const std::string& amz_date) {
    if (region.empty() || access_key.empty() || secret_key.empty() ||
        amz_date.size() < 8) {
        throw std::invalid_argument("AWS SigV4 credentials or date missing");
    }
    std::map<std::string, std::string> normalized_headers;
    for (const auto& [name, value] : headers) {
        normalized_headers[lowercase(name)] = normalize_header_value(value);
    }
    normalized_headers["x-amz-content-sha256"] = payload_hash;
    normalized_headers["x-amz-date"] = amz_date;
    if (!normalized_headers.contains("host") ||
        normalized_headers.at("host").empty()) {
        throw std::invalid_argument("AWS SigV4 host header missing");
    }

    std::string canonical_headers;
    std::string signed_headers;
    for (const auto& [name, value] : normalized_headers) {
        canonical_headers += name + ":" + value + "\n";
        if (!signed_headers.empty()) {
            signed_headers.push_back(';');
        }
        signed_headers += name;
    }
    const auto canonical_request =
        method + "\n" + canonical_uri + "\n" + canonical_query_value + "\n" +
        canonical_headers + "\n" + signed_headers + "\n" + payload_hash;
    const auto date = amz_date.substr(0, 8);
    const auto scope = date + "/" + region + "/s3/aws4_request";
    const auto string_to_sign =
        "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" +
        hex_lower(sha256(canonical_request));
    const auto date_key = hmac_sha256("AWS4" + secret_key, date);
    const auto region_key = hmac_sha256(date_key, region);
    const auto service_key = hmac_sha256(region_key, "s3");
    const auto signing_key = hmac_sha256(service_key, "aws4_request");
    const auto signature = hex_lower(hmac_sha256(signing_key, string_to_sign));
    return {"AWS4-HMAC-SHA256 Credential=" + access_key + "/" + scope +
                ",SignedHeaders=" + signed_headers + ",Signature=" +
                signature,
            canonical_request, string_to_sign};
}

class CurlBackendBase : public SyncBackend {
public:
    void close() override { cancelled_ = true; }

protected:
    explicit CurlBackendBase(long timeout_seconds)
        : timeout_seconds_(timeout_seconds) {
        initialize_curl();
    }

    void configure_common(CURL* handle, const std::string& url) const {
        curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
        curl_easy_setopt(handle, CURLOPT_TIMEOUT, timeout_seconds_);
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle, CURLOPT_USERAGENT, "OhMyMemeNative/0.1");
        curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION,
                         backend_transfer_progress);
        curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &cancelled_);
    }

    long timeout_seconds_;
    mutable std::atomic_bool cancelled_ = false;
};

class FtpSyncBackend final : public CurlBackendBase {
public:
    explicit FtpSyncBackend(const nlohmann::json& settings)
        : CurlBackendBase(
              (std::max)(1, settings.value("ftp_timeout", 15))),
          host_(settings.value("ftp_host", std::string())),
          port_(settings.value("ftp_port", 21)),
          user_(settings.value("ftp_user", std::string())),
          password_(settings.value("ftp_password", std::string())) {
        if (host_.empty()) {
            throw std::invalid_argument("FTP host not configured");
        }
        base_url_ = "ftp://" + host_ + ":" + std::to_string(port_);
    }

    void connect() override { test_connection(); }

    void ensure_directory(const std::string& path) override {
        const auto normalized = trim_slashes(path);
        if (normalized.empty()) {
            return;
        }
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        configure(handle, "/");
        curl_slist* commands = nullptr;
        std::string current;
        std::stringstream stream(normalized);
        std::string part;
        while (std::getline(stream, part, '/')) {
            if (part.empty()) {
                continue;
            }
            current += "/" + part;
            commands = curl_slist_append(
                commands, ("*MKD " + current).c_str());
            commands = curl_slist_append(
                commands, ("CWD " + current).c_str());
        }
        curl_easy_setopt(handle, CURLOPT_QUOTE, commands);
        std::vector<unsigned char> listing;
        curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 1L);
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &listing);
        const auto code = curl_easy_perform(handle);
        curl_slist_free_all(commands);
        curl_easy_cleanup(handle);
        check_curl(code, "FTP directory creation failed");
    }

    void write(const std::string& path,
               const std::vector<unsigned char>& bytes) override {
        write_cancellable(path, bytes, {});
    }

    void write_cancellable(
        const std::string& path, const std::vector<unsigned char>& bytes,
        const SyncCancelCallback& cancelled) override {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        configure(handle, path);
        UploadBuffer upload{&bytes, 0};
        curl_easy_setopt(handle, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(handle, CURLOPT_READFUNCTION, read_upload_bytes);
        curl_easy_setopt(handle, CURLOPT_READDATA, &upload);
        curl_easy_setopt(handle, CURLOPT_INFILESIZE_LARGE,
                         static_cast<curl_off_t>(bytes.size()));
        curl_easy_setopt(handle, CURLOPT_FTP_CREATE_MISSING_DIRS,
                         CURLFTP_CREATE_DIR_RETRY);
        configure_cancellation(handle, cancelled);
        const auto code = curl_easy_perform(handle);
        curl_easy_cleanup(handle);
        check_transfer(code, "FTP upload failed", cancelled);
    }

    void write_atomic(const std::string& path,
                      const std::vector<unsigned char>& bytes,
                      const SyncCancelCallback& cancelled) override {
        const auto temporary = temporary_remote_path(path);
        try {
            write_cancellable(temporary, bytes, cancelled);
            rename_file(temporary, path);
        } catch (...) {
            try {
                remove(temporary);
            } catch (...) {
            }
            throw;
        }
    }

    std::vector<unsigned char> read(const std::string& path) override {
        return read_cancellable(path, {});
    }

    std::vector<unsigned char> read_cancellable(
        const std::string& path,
        const SyncCancelCallback& cancelled) override {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        std::vector<unsigned char> body;
        configure(handle, path);
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body);
        configure_cancellation(handle, cancelled);
        const auto code = curl_easy_perform(handle);
        curl_easy_cleanup(handle);
        check_transfer(code, "FTP download failed", cancelled);
        return body;
    }

    bool exists(const std::string& path) override {
        const auto normalized = trim_slashes(path);
        const auto slash = normalized.find_last_of('/');
        const auto directory = slash == std::string::npos
                                   ? std::string()
                                   : normalized.substr(0, slash);
        const auto filename = slash == std::string::npos
                                  ? normalized
                                  : normalized.substr(slash + 1);
        if (filename.empty()) {
            return false;
        }
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        configure(handle, directory, true);
        std::vector<unsigned char> listing;
        curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 1L);
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &listing);
        const auto code = curl_easy_perform(handle);
        curl_easy_cleanup(handle);
        if (code == CURLE_REMOTE_FILE_NOT_FOUND ||
            code == CURLE_REMOTE_ACCESS_DENIED) {
            return false;
        }
        check_curl(code, "FTP existence check failed");
        std::istringstream lines(std::string(listing.begin(), listing.end()));
        std::string line;
        while (std::getline(lines, line)) {
            while (!line.empty() &&
                   (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            const auto listed = trim_slashes(line);
            const auto listed_slash = listed.find_last_of('/');
            const auto name = listed_slash == std::string::npos
                                  ? listed
                                  : listed.substr(listed_slash + 1);
            if (decode_path_component(name) == filename) {
                return true;
            }
        }
        return false;
    }

    bool remove(const std::string& path) override {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        configure(handle, "/");
        const auto command = "DELE /" + trim_slashes(path);
        curl_slist* commands = nullptr;
        commands = curl_slist_append(commands, command.c_str());
        curl_easy_setopt(handle, CURLOPT_QUOTE, commands);
        std::vector<unsigned char> listing;
        curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 1L);
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &listing);
        const auto code = curl_easy_perform(handle);
        long status = 0;
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(commands);
        curl_easy_cleanup(handle);
        return code == CURLE_OK || code == CURLE_REMOTE_FILE_NOT_FOUND ||
               status == 550;
    }

    std::vector<std::string> list(const std::string& path) override {
        const auto body = directory_listing(path);
        std::vector<std::string> result;
        std::istringstream lines(
            std::string(body.begin(), body.end()));
        std::string line;
        while (std::getline(lines, line)) {
            while (!line.empty() &&
                   (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            const auto normalized = trim_slashes(line);
            const auto slash = normalized.find_last_of('/');
            const auto name = slash == std::string::npos
                                  ? normalized
                                  : normalized.substr(slash + 1);
            if (!name.empty()) {
                result.push_back(decode_path_component(name));
            }
        }
        return result;
    }

    void test_connection() override {
        static_cast<void>(directory_listing("/"));
    }

private:
    void rename_file(const std::string& source,
                     const std::string& destination) {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        configure(handle, "/");
        curl_slist* commands = nullptr;
        const auto from = "RNFR /" + trim_slashes(source);
        const auto to = "RNTO /" + trim_slashes(destination);
        commands = curl_slist_append(commands, from.c_str());
        commands = curl_slist_append(commands, to.c_str());
        curl_easy_setopt(handle, CURLOPT_QUOTE, commands);
        curl_easy_setopt(handle, CURLOPT_NOBODY, 1L);
        const auto code = curl_easy_perform(handle);
        curl_slist_free_all(commands);
        curl_easy_cleanup(handle);
        check_curl(code, "FTP atomic replace failed");
    }

    void configure(CURL* handle, const std::string& path,
                   bool directory = false) const {
        const auto normalized = trim_slashes(path);
        auto url = base_url_ + "/" + encode_path(normalized);
        if (directory && !normalized.empty()) {
            url.push_back('/');
        }
        configure_common(handle, url);
        if (!user_.empty()) {
            curl_easy_setopt(handle, CURLOPT_USERNAME, user_.c_str());
            curl_easy_setopt(handle, CURLOPT_PASSWORD, password_.c_str());
        }
    }

    std::vector<unsigned char> directory_listing(const std::string& path) {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("FTP handle creation failed");
        }
        std::vector<unsigned char> body;
        configure(handle, path, true);
        curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 1L);
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body);
        const auto code = curl_easy_perform(handle);
        curl_easy_cleanup(handle);
        check_curl(code, "FTP directory listing failed");
        return body;
    }

    std::string host_;
    int port_;
    std::string user_;
    std::string password_;
    std::string base_url_;
};

class S3SyncBackend final : public CurlBackendBase {
public:
    S3SyncBackend(std::string endpoint, std::string region, std::string bucket,
                  std::string access_key, std::string secret_key,
                  std::string prefix)
        : CurlBackendBase(30),
          endpoint_(parse_http_endpoint(std::move(endpoint))),
          region_(std::move(region)),
          bucket_(trim_slashes(std::move(bucket))),
          access_key_(std::move(access_key)),
          secret_key_(std::move(secret_key)),
          prefix_(trim_slashes(std::move(prefix))) {
        if (region_.empty()) {
            region_ = "us-east-1";
        }
        if (bucket_.empty()) {
            throw std::invalid_argument("S3 bucket not configured");
        }
        if (access_key_.empty() != secret_key_.empty()) {
            throw std::invalid_argument("S3 credentials are incomplete");
        }
    }

    void connect() override {}

    void ensure_directory(const std::string&) override {}

    void write(const std::string& path,
               const std::vector<unsigned char>& bytes) override {
        write_cancellable(path, bytes, {});
    }

    void write_cancellable(
        const std::string& path, const std::vector<unsigned char>& bytes,
        const SyncCancelCallback& cancelled) override {
        const auto response =
            object_request("PUT", object_key(path), {}, bytes, cancelled);
        if (response.status < 200 || response.status >= 300) {
            throw std::runtime_error("S3 upload failed with HTTP " +
                                     std::to_string(response.status));
        }
    }

    void write_atomic(const std::string& path,
                      const std::vector<unsigned char>& bytes,
                      const SyncCancelCallback& cancelled) override {
        write_cancellable(path, bytes, cancelled);
    }

    std::vector<unsigned char> read(const std::string& path) override {
        return read_cancellable(path, {});
    }

    std::vector<unsigned char> read_cancellable(
        const std::string& path,
        const SyncCancelCallback& cancelled) override {
        const auto response =
            object_request("GET", object_key(path), {}, {}, cancelled);
        if (response.status != 200) {
            throw std::runtime_error("S3 download failed with HTTP " +
                                     std::to_string(response.status));
        }
        return response.body;
    }

    bool exists(const std::string& path) override {
        const auto response = object_request("HEAD", object_key(path), {}, {});
        if (response.status == 404) {
            return false;
        }
        if (response.status < 200 || response.status >= 300) {
            throw std::runtime_error("S3 existence check failed with HTTP " +
                                     std::to_string(response.status));
        }
        return true;
    }

    bool remove(const std::string& path) override {
        const auto response =
            object_request("DELETE", object_key(path), {}, {});
        return response.status == 404 ||
               (response.status >= 200 && response.status < 300);
    }

    std::vector<std::string> list(const std::string& path) override {
        auto list_prefix = object_key(path);
        if (!list_prefix.empty() && !list_prefix.ends_with('/')) {
            list_prefix.push_back('/');
        }
        std::vector<std::string> result;
        std::string continuation;
        while (true) {
            std::vector<std::pair<std::string, std::string>> query = {
                {"list-type", "2"}, {"prefix", list_prefix}};
            if (!continuation.empty()) {
                query.emplace_back("continuation-token", continuation);
            }
            const auto response = bucket_request("GET", query);
            if (response.status != 200) {
                throw std::runtime_error("S3 listing failed with HTTP " +
                                         std::to_string(response.status));
            }
            pugi::xml_document document;
            if (!document.load_buffer(response.body.data(),
                                      response.body.size())) {
                throw std::runtime_error("S3 listing response is invalid XML");
            }
            for (const auto& node : document.select_nodes(
                     "//*[local-name()='Contents']/*[local-name()='Key']")) {
                const auto key = std::string(node.node().child_value());
                if (!key.ends_with('/') && key.starts_with(list_prefix)) {
                    result.push_back(key.substr(list_prefix.size()));
                }
            }
            const auto truncated = document.select_node(
                "//*[local-name()='IsTruncated']");
            if (!truncated ||
                lowercase(truncated.node().child_value()) != "true") {
                break;
            }
            const auto token = document.select_node(
                "//*[local-name()='NextContinuationToken']");
            continuation = token ? token.node().child_value() : "";
            if (continuation.empty()) {
                throw std::runtime_error(
                    "S3 listing omitted continuation token");
            }
        }
        return result;
    }

    void test_connection() override {
        const auto response = bucket_request(
            "GET", {{"list-type", "2"}, {"max-keys", "1"},
                    {"prefix", prefix_.empty() ? "" : prefix_ + "/"}});
        if (response.status != 200) {
            throw std::runtime_error("S3 connection failed with HTTP " +
                                     std::to_string(response.status));
        }
    }

private:
    std::string object_key(const std::string& path) const {
        const auto relative = trim_slashes(path);
        if (prefix_.empty()) {
            return relative;
        }
        return relative.empty() ? prefix_ : prefix_ + "/" + relative;
    }

    std::string request_uri(const std::string& key) const {
        std::string path = endpoint_.path;
        if (!path.empty()) {
            path.push_back('/');
        }
        path += bucket_;
        if (!key.empty()) {
            path += "/" + key;
        }
        return "/" + encode_path(path);
    }

    CurlResponse bucket_request(
        const std::string& method,
        const std::vector<std::pair<std::string, std::string>>& query) const {
        return request(method, "", query, {}, {});
    }

    CurlResponse object_request(
        const std::string& method, const std::string& key,
        const std::vector<std::pair<std::string, std::string>>& query,
        const std::vector<unsigned char>& body,
        const SyncCancelCallback& cancelled = {}) const {
        if (key.empty()) {
            throw std::invalid_argument("S3 object key is empty");
        }
        return request(method, key, query, body, cancelled);
    }

    CurlResponse request(
        const std::string& method, const std::string& key,
        const std::vector<std::pair<std::string, std::string>>& query,
        const std::vector<unsigned char>& body,
        const SyncCancelCallback& cancelled) const {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("S3 handle creation failed");
        }
        CurlResponse response;
        const auto uri = request_uri(key);
        const auto query_value = canonical_query(query);
        auto url = endpoint_.origin + uri;
        if (!query_value.empty()) {
            url += "?" + query_value;
        }
        const auto payload_hash = hex_lower(sha256(body));
        const auto amz_date = current_amz_date();
        std::map<std::string, std::string> signed_values = {
            {"host", endpoint_.host}};
        std::vector<std::string> request_headers = {
            "Host: " + endpoint_.host,
            "x-amz-content-sha256: " + payload_hash,
            "x-amz-date: " + amz_date};
        if (!access_key_.empty()) {
            const auto signature = make_aws_s3_signature(
                method, uri, query_value, signed_values, payload_hash, region_,
                access_key_, secret_key_, amz_date);
            request_headers.push_back("Authorization: " +
                                      signature.authorization);
        }
        if (method == "PUT") {
            request_headers.push_back(
                "Content-Type: application/octet-stream");
            request_headers.push_back("Expect:");
        }
        curl_slist* headers = nullptr;
        for (const auto& value : request_headers) {
            headers = curl_slist_append(headers, value.c_str());
        }
        configure_common(handle, url);
        curl_easy_setopt(handle, CURLOPT_CUSTOMREQUEST, method.c_str());
        curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response.body);
        if (method == "HEAD") {
            curl_easy_setopt(handle, CURLOPT_NOBODY, 1L);
        }
        if (method == "PUT") {
            curl_easy_setopt(handle, CURLOPT_POSTFIELDS,
                             body.empty()
                                 ? ""
                                 : reinterpret_cast<const char*>(body.data()));
            curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(body.size()));
        }
        configure_cancellation(handle, cancelled);
        const auto code = curl_easy_perform(handle);
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &response.status);
        curl_slist_free_all(headers);
        curl_easy_cleanup(handle);
        check_transfer(code, "S3 request failed", cancelled);
        return response;
    }

    HttpEndpoint endpoint_;
    std::string region_;
    std::string bucket_;
    std::string access_key_;
    std::string secret_key_;
    std::string prefix_;
};

class WebDavSyncBackend final : public CurlBackendBase {
public:
    explicit WebDavSyncBackend(const nlohmann::json& settings)
        : CurlBackendBase((std::max)(1, settings.value("webdav_timeout", 30))),
          base_url_(settings.value("webdav_url", std::string())),
          user_(settings.value("webdav_user", std::string())),
          password_(settings.value("webdav_password", std::string())) {
        if (!(base_url_.starts_with("http://") ||
              base_url_.starts_with("https://"))) {
            throw std::invalid_argument(
                "WebDAV URL must start with http:// or https://");
        }
        while (base_url_.ends_with('/')) {
            base_url_.pop_back();
        }
    }

    void connect() override {}

    void ensure_directory(const std::string& path) override {
        std::string current;
        std::stringstream stream(trim_slashes(path));
        std::string part;
        while (std::getline(stream, part, '/')) {
            if (part.empty()) {
                continue;
            }
            current += "/" + part;
            const auto response = request("MKCOL", current, {}, {});
            if (response.status != 201 && response.status != 405 &&
                response.status != 301 && response.status != 302) {
                throw std::runtime_error("WebDAV MKCOL failed with HTTP " +
                                         std::to_string(response.status));
            }
        }
    }

    void write(const std::string& path,
               const std::vector<unsigned char>& bytes) override {
        write_cancellable(path, bytes, {});
    }

    void write_cancellable(
        const std::string& path, const std::vector<unsigned char>& bytes,
        const SyncCancelCallback& cancelled) override {
        const auto response = request(
            "PUT", path, bytes, {"Content-Type: application/octet-stream"},
            cancelled);
        if (response.status < 200 || response.status >= 300) {
            throw std::runtime_error("WebDAV upload failed with HTTP " +
                                     std::to_string(response.status));
        }
    }

    void write_atomic(const std::string& path,
                      const std::vector<unsigned char>& bytes,
                      const SyncCancelCallback& cancelled) override {
        const auto temporary = temporary_remote_path(path);
        try {
            write_cancellable(temporary, bytes, cancelled);
            if (cancelled && cancelled()) {
                throw SyncCancelledError();
            }
            const auto destination =
                base_url_ + "/" + encode_path(trim_slashes(path));
            const auto response = request(
                "MOVE", temporary, {},
                {"Destination: " + destination, "Overwrite: T"}, {});
            if (response.status != 201 && response.status != 204) {
                throw std::runtime_error("WebDAV atomic replace failed with HTTP " +
                                         std::to_string(response.status));
            }
        } catch (...) {
            try {
                remove(temporary);
            } catch (...) {
            }
            throw;
        }
    }

    std::vector<unsigned char> read(const std::string& path) override {
        return read_cancellable(path, {});
    }

    std::vector<unsigned char> read_cancellable(
        const std::string& path,
        const SyncCancelCallback& cancelled) override {
        const auto response = request("GET", path, {}, {}, cancelled);
        if (response.status != 200) {
            throw std::runtime_error("WebDAV download failed with HTTP " +
                                     std::to_string(response.status));
        }
        return response.body;
    }

    bool exists(const std::string& path) override {
        auto response = request("PROPFIND", path, {}, {"Depth: 0"});
        if (response.status == 404) {
            return false;
        }
        if (response.status == 405 || response.status == 501) {
            response = request("HEAD", path, {}, {});
        }
        if (response.status == 404) {
            return false;
        }
        if (response.status != 200 && response.status != 204 &&
            response.status != 207) {
            throw std::runtime_error("WebDAV existence check failed with HTTP " +
                                     std::to_string(response.status));
        }
        return true;
    }

    bool remove(const std::string& path) override {
        const auto response = request("DELETE", path, {}, {});
        return response.status == 200 || response.status == 204 ||
               response.status == 404;
    }

    std::vector<std::string> list(const std::string& path) override {
        const auto response = request("PROPFIND", path, {}, {"Depth: 1"});
        if (response.status != 207 && response.status != 200) {
            throw std::runtime_error("WebDAV listing failed with HTTP " +
                                     std::to_string(response.status));
        }
        pugi::xml_document document;
        const auto parsed = document.load_buffer(response.body.data(),
                                                 response.body.size());
        if (!parsed) {
            throw std::runtime_error("WebDAV response is not valid XML");
        }
        const auto base = trim_slashes(path);
        std::vector<std::string> result;
        for (const auto& node : document.select_nodes(
                 "//*[local-name()='response']/*[local-name()='href']")) {
            auto href = std::string(node.node().child_value());
            if (href.empty() || href.ends_with('/')) {
                continue;
            }
            const auto slash = href.find_last_of('/');
            auto name = slash == std::string::npos ? href : href.substr(slash + 1);
            if (!name.empty() && name != base) {
                result.push_back(decode_path_component(name));
            }
        }
        return result;
    }

    void test_connection() override {
        const auto response = request("PROPFIND", "/", {}, {"Depth: 0"});
        if (response.status != 200 && response.status != 207) {
            throw std::runtime_error("WebDAV connection failed with HTTP " +
                                     std::to_string(response.status));
        }
    }

private:
    CurlResponse request(const std::string& method, const std::string& path,
                          const std::vector<unsigned char>& body,
                          const std::vector<std::string>& headers,
                          const SyncCancelCallback& cancelled = {}) const {
        CURL* handle = curl_easy_init();
        if (!handle) {
            throw std::runtime_error("WebDAV handle creation failed");
        }
        CurlResponse response;
        configure_common(handle,
                         base_url_ + "/" + encode_path(trim_slashes(path)));
        curl_easy_setopt(handle, CURLOPT_CUSTOMREQUEST, method.c_str());
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_bytes);
        curl_easy_setopt(handle, CURLOPT_WRITEDATA, &response.body);
        if (!user_.empty()) {
            curl_easy_setopt(handle, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
            curl_easy_setopt(handle, CURLOPT_USERNAME, user_.c_str());
            curl_easy_setopt(handle, CURLOPT_PASSWORD, password_.c_str());
        }
        if (!body.empty() || method == "PUT") {
            curl_easy_setopt(handle, CURLOPT_POSTFIELDS,
                             body.empty()
                                 ? ""
                                 : reinterpret_cast<const char*>(body.data()));
            curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(body.size()));
        }
        curl_slist* list = nullptr;
        for (const auto& header : headers) {
            list = curl_slist_append(list, header.c_str());
        }
        if (list) {
            curl_easy_setopt(handle, CURLOPT_HTTPHEADER, list);
        }
        configure_cancellation(handle, cancelled);
        const auto code = curl_easy_perform(handle);
        curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &response.status);
        curl_slist_free_all(list);
        curl_easy_cleanup(handle);
        check_transfer(code, "WebDAV request failed", cancelled);
        return response;
    }

    std::string base_url_;
    std::string user_;
    std::string password_;
};

}  // namespace

AwsSigV4Signature sign_aws_s3_request(
    const std::string& method, const std::string& canonical_uri,
    const std::string& canonical_query_value,
    const std::map<std::string, std::string>& headers,
    const std::string& payload_hash, const std::string& region,
    const std::string& access_key, const std::string& secret_key,
    const std::string& amz_date) {
    return make_aws_s3_signature(
        method, canonical_uri, canonical_query_value, headers, payload_hash,
        region, access_key, secret_key, amz_date);
}

std::shared_ptr<SyncBackend> create_sync_transport(
    const nlohmann::json& settings) {
    const auto type = settings.value("sync_type", std::string());
    if (type == "ftp") {
        return std::make_shared<FtpSyncBackend>(settings);
    }
    if (type == "webdav") {
        return std::make_shared<WebDavSyncBackend>(settings);
    }
    if (type == "s3") {
        const auto endpoint = settings.value("s3_endpoint", std::string());
        if (endpoint.empty()) {
            throw std::invalid_argument("S3 endpoint not configured");
        }
        return std::make_shared<S3SyncBackend>(
            endpoint, settings.value("s3_region", std::string()),
            settings.value("s3_bucket", std::string()),
            settings.value("s3_access_key", std::string()),
            settings.value("s3_secret_key", std::string()),
            settings.value("s3_path", std::string()));
    }
    if (type == "r2") {
        const auto account =
            settings.value("r2_account_id", std::string());
        const auto access_key =
            settings.value("r2_access_key_id", std::string());
        const auto secret_key =
            settings.value("r2_secret_access_key", std::string());
        if (account.empty()) {
            throw std::invalid_argument("R2 account ID not configured");
        }
        if (settings.value("r2_bucket", std::string()).empty()) {
            throw std::invalid_argument("R2 bucket not configured");
        }
        if (access_key.empty() || secret_key.empty()) {
            throw std::invalid_argument("R2 credentials not configured");
        }
        return std::make_shared<S3SyncBackend>(
            "https://" + account + ".r2.cloudflarestorage.com", "auto",
            settings.value("r2_bucket", std::string()), access_key, secret_key,
            settings.value("r2_path", std::string()));
    }
    return nullptr;
}

}  // namespace ohmymeme
