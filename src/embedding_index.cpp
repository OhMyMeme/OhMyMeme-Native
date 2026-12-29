#include "ohmymeme/embedding_index.h"

#include <openssl/evp.h>
#include <curl/curl.h>
#include <sqlite3.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace ohmymeme {
namespace {

std::string hex_digest(const unsigned char* bytes, unsigned length) {
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned index = 0; index < length; ++index) {
        output << std::setw(2) << static_cast<unsigned>(bytes[index]);
    }
    return output.str();
}

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (!context || EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(context);
        return {};
    }
    std::array<char, 64 * 1024> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 &&
            EVP_DigestUpdate(context, buffer.data(),
                             static_cast<std::size_t>(count)) != 1) {
            EVP_MD_CTX_free(context);
            return {};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned length = 0;
    if (EVP_DigestFinal_ex(context, digest.data(), &length) != 1) {
        EVP_MD_CTX_free(context);
        return {};
    }
    EVP_MD_CTX_free(context);
    return hex_digest(digest.data(), length);
}

void execute(sqlite3* database, const char* sql) {
    char* message = nullptr;
    if (sqlite3_exec(database, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        const std::string error = message ? message : "sqlite_error";
        sqlite3_free(message);
        throw std::runtime_error(error);
    }
}

std::vector<float> normalized(std::vector<float> values,
                              std::size_t dimension) {
    if (values.size() != dimension) {
        throw std::runtime_error("embedding_dimension_mismatch");
    }
    double sum = 0.0;
    for (const auto value : values) {
        sum += static_cast<double>(value) * value;
    }
    const auto length = std::sqrt(sum);
    if (length <= 0.0) {
        throw std::runtime_error("empty_embedding");
    }
    for (auto& value : values) {
        value = static_cast<float>(value / length);
    }
    return values;
}

struct CurlDownloadContext {
    std::FILE* file = nullptr;
    const std::function<bool(std::uint64_t, std::uint64_t)>* progress = nullptr;
};

std::size_t write_download(char* data, std::size_t size, std::size_t count,
                           void* userdata) {
    auto* context = static_cast<CurlDownloadContext*>(userdata);
    return std::fwrite(data, size, count, context->file);
}

int update_download(void* userdata, curl_off_t total, curl_off_t now,
                    curl_off_t, curl_off_t) {
    const auto* context = static_cast<CurlDownloadContext*>(userdata);
    return (*context->progress)(static_cast<std::uint64_t>(now),
                                static_cast<std::uint64_t>(total))
               ? 0
               : 1;
}

bool download_with_curl(
    const std::string& url, const std::filesystem::path& path,
    const std::function<bool(std::uint64_t, std::uint64_t)>& progress) {
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || !file) {
        return false;
    }
    auto* curl = curl_easy_init();
    if (!curl) {
        std::fclose(file);
        return false;
    }
    CurlDownloadContext context{file, &progress};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_download);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, update_download);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
    const auto result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    std::fclose(file);
    return result == CURLE_OK;
}

void replace_file(const std::filesystem::path& source,
                  const std::filesystem::path& destination) {
    if (!MoveFileExW(source.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw std::runtime_error("model_replace_failed");
    }
}

std::string utf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const auto size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        throw std::runtime_error("runtime_text_phrase_utf8_invalid");
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), result.data(), size,
                            nullptr, nullptr) != size) {
        throw std::runtime_error("runtime_text_phrase_utf8_invalid");
    }
    return result;
}

}  // namespace

EmbeddingModelContract default_embedding_model_contract() {
    return {
        "chinese-clip-vit-base-patch16-int8-f2690486",
        "f26904860903e70e050b8f48255e5f48401816e9",
        L"chinese-clip-vit-base-patch16-int8.onnx",
        L"chinese-clip-vocab.txt",
        "https://huggingface.co/Xenova/chinese-clip-vit-base-patch16/resolve/"
        "f26904860903e70e050b8f48255e5f48401816e9/onnx/"
        "model_quantized.onnx",
        "https://huggingface.co/Xenova/chinese-clip-vit-base-patch16/resolve/"
        "f26904860903e70e050b8f48255e5f48401816e9/vocab.txt",
        "a2c2849329eafb24100acec5a9421a39f8cb445296444c5c98855b69e5e7a751",
        "45bbac6b341c319adc98a532532882e91a9cefc0329aa57bac9ae761c27b291c",
        190842404,
        109540,
        512,
    };
}

EmbeddingModelStatus validate_runtime_text_model_assets(
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract) {
    const auto model = model_directory / contract.model_filename;
    const auto vocab = model_directory / contract.vocab_filename;
    if (!std::filesystem::is_regular_file(model) ||
        !std::filesystem::is_regular_file(vocab)) {
        return EmbeddingModelStatus::missing;
    }
    std::error_code error;
    if (std::filesystem::file_size(model, error) != contract.model_size ||
        error ||
        std::filesystem::file_size(vocab, error) != contract.vocab_size ||
        error || sha256_file(model) != contract.model_sha256 ||
        sha256_file(vocab) != contract.vocab_sha256) {
        return EmbeddingModelStatus::hash_error;
    }
    return EmbeddingModelStatus::ready;
}

bool provision_runtime_text_model_assets(
    const std::filesystem::path& packaged_directory,
    const std::filesystem::path& model_directory,
    const RuntimeTextModelContract& contract) {
    if (validate_runtime_text_model_assets(model_directory, contract) ==
        EmbeddingModelStatus::ready) {
        return true;
    }
    if (validate_runtime_text_model_assets(packaged_directory, contract) !=
        EmbeddingModelStatus::ready) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(model_directory, error);
    if (error) {
        return false;
    }
    const auto attributes = GetFileAttributesW(model_directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }
    const auto copy_asset = [&](const std::filesystem::path& name) {
        const auto source = packaged_directory / name;
        const auto destination = model_directory / name;
        const auto part =
            std::filesystem::path(destination.wstring() + L".part");
        const auto destination_attributes =
            GetFileAttributesW(destination.c_str());
        if (destination_attributes != INVALID_FILE_ATTRIBUTES &&
            (destination_attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return false;
        }
        std::filesystem::remove(part, error);
        error.clear();
        std::filesystem::copy_file(source, part,
                                   std::filesystem::copy_options::overwrite_existing,
                                   error);
        if (error ||
            !MoveFileExW(part.c_str(), destination.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(part, error);
            return false;
        }
        return true;
    };
    if (!copy_asset(contract.model_filename) ||
        !copy_asset(contract.vocab_filename)) {
        return false;
    }
    return validate_runtime_text_model_assets(model_directory, contract) ==
           EmbeddingModelStatus::ready;
}

std::string sha256_bytes(const std::string& value) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned length = 0;
    if (EVP_Digest(value.data(), value.size(), digest.data(), &length,
                   EVP_sha256(), nullptr) != 1) {
        return {};
    }
    return hex_digest(digest.data(), length);
}

EmbeddingModelManager::EmbeddingModelManager(
    std::filesystem::path model_directory, EmbeddingModelContract contract,
    EmbeddingModelManagerCallbacks callbacks)
    : model_directory_(std::move(model_directory)),
      contract_(std::move(contract)),
      callbacks_(std::move(callbacks)) {
    if (!callbacks_.download_file) {
        callbacks_.download_file = download_with_curl;
    }
    progress_.bytes_total = static_cast<std::uint64_t>(
        contract_.model_size + contract_.vocab_size);
}

EmbeddingModelManager::~EmbeddingModelManager() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool EmbeddingModelManager::start() {
    std::unique_lock lock(mutex_);
    if (active_) {
        return false;
    }
    lock.unlock();
    if (worker_.joinable()) {
        worker_.join();
    }
    lock.lock();
    cancel_requested_ = false;
    active_ = true;
    progress_ = {EmbeddingProvisionStatus::downloading, 0,
                 static_cast<std::uint64_t>(contract_.model_size +
                                            contract_.vocab_size),
                 contract_.model_filename.string(), {}};
    worker_ = std::thread(&EmbeddingModelManager::run, this);
    return true;
}

void EmbeddingModelManager::cancel() {
    cancel_requested_ = true;
}

bool EmbeddingModelManager::wait(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [this] { return !active_; });
}

EmbeddingProvisionProgress EmbeddingModelManager::progress() const {
    std::scoped_lock lock(mutex_);
    return progress_;
}

void EmbeddingModelManager::remove_assets() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::error_code error;
    for (const auto& name : {contract_.model_filename,
                             contract_.vocab_filename}) {
        std::filesystem::remove(model_directory_ / name, error);
        std::filesystem::remove(model_directory_ / (name.wstring() + L".part"),
                                error);
    }
    std::scoped_lock lock(mutex_);
    active_ = false;
    progress_ = {EmbeddingProvisionStatus::not_ready, 0,
                 static_cast<std::uint64_t>(contract_.model_size +
                                            contract_.vocab_size),
                 {}, {}};
}

bool EmbeddingModelManager::download_asset(
    const std::string& url, const std::filesystem::path& temporary,
    std::uint64_t base, std::uint64_t expected_size, const std::string& name) {
    {
        std::scoped_lock lock(mutex_);
        progress_.current_file = name;
    }
    return callbacks_.download_file(
        url, temporary,
        [this, base, expected_size](std::uint64_t done,
                                    std::uint64_t total) {
            if (cancel_requested_) {
                return false;
            }
            std::scoped_lock lock(mutex_);
            const auto bounded = expected_size == 0
                                     ? done
                                     : (std::min)(done, expected_size);
            progress_.bytes_done = base + bounded;
            if (progress_.bytes_total == 0 && total != 0) {
                progress_.bytes_total = base + total;
            }
            return true;
        });
}

void EmbeddingModelManager::run() {
    std::error_code error;
    try {
        std::filesystem::create_directories(model_directory_);
        const auto model = model_directory_ / contract_.model_filename;
        const auto vocab = model_directory_ / contract_.vocab_filename;
        const auto model_part = model_directory_ /
                                (contract_.model_filename.wstring() + L".part");
        const auto vocab_part = model_directory_ /
                                (contract_.vocab_filename.wstring() + L".part");
        std::filesystem::remove(model_part, error);
        std::filesystem::remove(vocab_part, error);
        if (!download_asset(contract_.model_url, model_part, 0,
                            contract_.model_size,
                            contract_.model_filename.string()) ||
            !download_asset(contract_.vocab_url, vocab_part,
                            static_cast<std::uint64_t>(contract_.model_size),
                            contract_.vocab_size,
                            contract_.vocab_filename.string())) {
            if (!cancel_requested_) {
                throw std::runtime_error("model_download_failed");
            }
        }
        if (cancel_requested_) {
            std::filesystem::remove(model_part, error);
            std::filesystem::remove(vocab_part, error);
            std::scoped_lock lock(mutex_);
            progress_.status = EmbeddingProvisionStatus::cancelled;
        } else {
            {
                std::scoped_lock lock(mutex_);
                progress_.status = EmbeddingProvisionStatus::validating;
                progress_.current_file.clear();
            }
            if ((contract_.model_size != 0 &&
                 std::filesystem::file_size(model_part) !=
                     contract_.model_size) ||
                (contract_.vocab_size != 0 &&
                 std::filesystem::file_size(vocab_part) !=
                     contract_.vocab_size) ||
                sha256_file(model_part) != contract_.model_sha256 ||
                sha256_file(vocab_part) != contract_.vocab_sha256) {
                throw std::runtime_error("model_hash_error");
            }
            replace_file(model_part, model);
            replace_file(vocab_part, vocab);
            std::scoped_lock lock(mutex_);
            progress_.status = EmbeddingProvisionStatus::ready;
            progress_.bytes_done = progress_.bytes_total;
        }
    } catch (const std::exception& exception) {
        std::scoped_lock lock(mutex_);
        progress_.status = cancel_requested_
                               ? EmbeddingProvisionStatus::cancelled
                               : EmbeddingProvisionStatus::error;
        progress_.error = cancel_requested_ ? "" : exception.what();
    }
    {
        std::scoped_lock lock(mutex_);
        active_ = false;
    }
    changed_.notify_all();
}

EmbeddingIndex::EmbeddingIndex(std::filesystem::path index_path,
                               std::filesystem::path model_directory,
                               EmbeddingModelContract contract,
                               EmbeddingIndexCallbacks callbacks,
                               std::size_t queue_capacity)
    : index_path_(std::move(index_path)),
      model_directory_(std::move(model_directory)),
      contract_(std::move(contract)),
      callbacks_(std::move(callbacks)),
      queue_capacity_(std::max<std::size_t>(1, queue_capacity)) {
    state_.model_id = contract_.model_id;
    open_index();
}

EmbeddingIndex::~EmbeddingIndex() {
    stop();
    std::scoped_lock lock(database_mutex_);
    if (database_) {
        sqlite3_close(database_);
        database_ = nullptr;
    }
}

void EmbeddingIndex::open_index() {
    if (!index_path_.parent_path().empty()) {
        std::filesystem::create_directories(index_path_.parent_path());
    }
    if (sqlite3_open_v2(index_path_.string().c_str(), &database_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        throw std::runtime_error("embedding_index_open_failed");
    }
    execute(database_, "PRAGMA journal_mode=WAL;");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS embedding_meta (key TEXT PRIMARY KEY,"
            "value TEXT NOT NULL);");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS embedding_records ("
            "meme_id INTEGER PRIMARY KEY,file_hash TEXT NOT NULL,"
            "model_id TEXT NOT NULL,dimension INTEGER NOT NULL,"
            "values_blob BLOB NOT NULL);");
}

EmbeddingModelState EmbeddingIndex::validate_model() {
    const auto model = model_directory_ / contract_.model_filename;
    const auto vocab = model_directory_ / contract_.vocab_filename;
    state_ = {EmbeddingModelStatus::missing, contract_.model_id, {}};
    if (!std::filesystem::is_regular_file(model) ||
        !std::filesystem::is_regular_file(vocab)) {
        state_.error = "model_missing";
        return state_;
    }
    if ((contract_.model_size != 0 &&
         std::filesystem::file_size(model) != contract_.model_size) ||
        sha256_file(model) != contract_.model_sha256 ||
        sha256_file(vocab) != contract_.vocab_sha256) {
        state_.status = EmbeddingModelStatus::hash_error;
        state_.error = "model_hash_error";
        return state_;
    }
    try {
        if (!callbacks_.probe_dimension) {
            throw std::runtime_error("runtime_unavailable");
        }
        if (callbacks_.probe_dimension(model, vocab) != contract_.dimension) {
            state_.status = EmbeddingModelStatus::dimension_mismatch;
            state_.error = "model_dimension_mismatch";
            return state_;
        }
    } catch (...) {
        state_.status = EmbeddingModelStatus::corrupt;
        state_.error = "model_corrupt";
        return state_;
    }
    ensure_model_version();
    state_.status = EmbeddingModelStatus::ready;
    return state_;
}

void EmbeddingIndex::ensure_model_version() {
    std::scoped_lock lock(database_mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string stored;
    if (sqlite3_prepare_v2(database_,
                           "SELECT value FROM embedding_meta WHERE key="
                           "'model_id' LIMIT 1;",
                           -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* text = sqlite3_column_text(statement, 0);
        stored = text ? reinterpret_cast<const char*>(text) : "";
    }
    sqlite3_finalize(statement);
    if (stored != contract_.model_id) {
        execute(database_, "DELETE FROM embedding_records;");
    }
    if (sqlite3_prepare_v2(
            database_,
            "INSERT OR REPLACE INTO embedding_meta(key,value) VALUES("
            "'model_id',?);",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("embedding_meta_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                      SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) {
        sqlite3_finalize(statement);
        throw std::runtime_error("embedding_meta_write_failed");
    }
    sqlite3_finalize(statement);
}

void EmbeddingIndex::start() {
    std::scoped_lock lock(queue_mutex_);
    if (running_ || state_.status != EmbeddingModelStatus::ready) {
        return;
    }
    stopping_ = false;
    running_ = true;
    worker_ = std::thread(&EmbeddingIndex::worker_loop, this);
}

bool EmbeddingIndex::enqueue_image(EmbeddingSource source) {
    if (const auto existing = get(source.meme_id);
        existing && existing->file_hash == source.file_hash) {
        return true;
    }
    std::scoped_lock lock(queue_mutex_);
    if (!running_ || stopping_ || queue_.size() >= queue_capacity_) {
        return false;
    }
    queue_.push(std::move(source));
    queue_changed_.notify_one();
    return true;
}

bool EmbeddingIndex::wait_for_idle(std::chrono::milliseconds timeout) {
    std::unique_lock lock(queue_mutex_);
    return idle_changed_.wait_for(lock, timeout,
                                  [this] { return queue_.empty() && !active_; });
}

void EmbeddingIndex::cancel_pending() {
    std::scoped_lock lock(queue_mutex_);
    while (!queue_.empty()) {
        queue_.pop();
    }
    state_.status = EmbeddingModelStatus::cancelled;
    idle_changed_.notify_all();
}

void EmbeddingIndex::stop() {
    {
        std::scoped_lock lock(queue_mutex_);
        if (!running_) {
            return;
        }
        stopping_ = true;
        while (!queue_.empty()) {
            queue_.pop();
        }
    }
    queue_changed_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::scoped_lock lock(queue_mutex_);
    running_ = false;
    stopping_ = false;
    active_ = false;
}

void EmbeddingIndex::worker_loop() {
    for (;;) {
        EmbeddingSource source;
        {
            std::unique_lock lock(queue_mutex_);
            queue_changed_.wait(lock,
                                [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                break;
            }
            source = std::move(queue_.front());
            queue_.pop();
            active_ = true;
        }
        try {
            if (callbacks_.embed_image) {
                upsert(source,
                       normalized(callbacks_.embed_image(source.path),
                                  contract_.dimension));
            }
        } catch (...) {
        }
        {
            std::scoped_lock lock(queue_mutex_);
            active_ = false;
            if (queue_.empty()) {
                idle_changed_.notify_all();
            }
        }
    }
    std::scoped_lock lock(queue_mutex_);
    active_ = false;
    idle_changed_.notify_all();
}

void EmbeddingIndex::upsert(const EmbeddingSource& source,
                            std::vector<float> values) {
    std::scoped_lock lock(database_mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "INSERT OR REPLACE INTO embedding_records("
            "meme_id,file_hash,model_id,dimension,values_blob) VALUES(?,?,?,?,?);",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("embedding_upsert_prepare_failed");
    }
    sqlite3_bind_int64(statement, 1, source.meme_id);
    sqlite3_bind_text(statement, 2, source.file_hash.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, contract_.model_id.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 4,
                       static_cast<sqlite3_int64>(contract_.dimension));
    sqlite3_bind_blob(statement, 5, values.data(),
                      static_cast<int>(values.size() * sizeof(float)),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) {
        sqlite3_finalize(statement);
        throw std::runtime_error("embedding_upsert_failed");
    }
    sqlite3_finalize(statement);
}

std::optional<EmbeddingRecord> EmbeddingIndex::get(long long meme_id) const {
    std::scoped_lock lock(database_mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT file_hash,dimension,values_blob FROM embedding_records "
            "WHERE meme_id=? AND model_id=? LIMIT 1;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_int64(statement, 1, meme_id);
    sqlite3_bind_text(statement, 2, contract_.model_id.c_str(), -1,
                      SQLITE_TRANSIENT);
    std::optional<EmbeddingRecord> result;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        const auto dimension = sqlite3_column_int64(statement, 1);
        const auto bytes = sqlite3_column_bytes(statement, 2);
        const auto* blob = sqlite3_column_blob(statement, 2);
        if (dimension > 0 && bytes == dimension * sizeof(float) && blob) {
            EmbeddingRecord record;
            record.meme_id = meme_id;
            const auto* hash = sqlite3_column_text(statement, 0);
            record.file_hash =
                hash ? reinterpret_cast<const char*>(hash) : "";
            record.values.resize(static_cast<std::size_t>(dimension));
            std::memcpy(record.values.data(), blob,
                        static_cast<std::size_t>(bytes));
            result = std::move(record);
        }
    }
    sqlite3_finalize(statement);
    return result;
}

void EmbeddingIndex::remove(long long meme_id) {
    std::scoped_lock lock(database_mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_,
                           "DELETE FROM embedding_records WHERE meme_id=?;", -1,
                           &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_int64(statement, 1, meme_id);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

std::vector<EmbeddingMatch> EmbeddingIndex::search_text(
    const std::wstring& text, std::size_t limit, float threshold) const {
    if (text.empty() || limit == 0 || !callbacks_.embed_text) {
        return {};
    }
    std::vector<float> query;
    try {
        query = normalized(callbacks_.embed_text(text), contract_.dimension);
    } catch (...) {
        return {};
    }
    std::vector<EmbeddingMatch> result;
    std::scoped_lock lock(database_mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT meme_id,dimension,values_blob FROM embedding_records "
            "WHERE model_id=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return {};
    }
    sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                      SQLITE_TRANSIENT);
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const auto dimension = sqlite3_column_int64(statement, 1);
        const auto bytes = sqlite3_column_bytes(statement, 2);
        const auto* values =
            static_cast<const float*>(sqlite3_column_blob(statement, 2));
        if (!values || dimension != static_cast<sqlite3_int64>(query.size()) ||
            bytes != dimension * sizeof(float)) {
            continue;
        }
        float score = 0.0F;
        for (std::size_t index = 0; index < query.size(); ++index) {
            score += query[index] * values[index];
        }
        if (score >= threshold) {
            result.push_back({sqlite3_column_int64(statement, 0), score});
        }
    }
    sqlite3_finalize(statement);
    std::sort(result.begin(), result.end(), [](const auto& left,
                                               const auto& right) {
        return left.score != right.score ? left.score > right.score
                                         : left.meme_id < right.meme_id;
    });
    if (result.size() > limit) {
        result.resize(limit);
    }
    return result;
}

void EmbeddingIndex::release_model_memory() {
    stop();
    if (callbacks_.release_runtime) {
        callbacks_.release_runtime();
    }
}

void EmbeddingIndex::checkpoint() {
    std::scoped_lock lock(database_mutex_);
    if (!database_ ||
        sqlite3_wal_checkpoint_v2(database_, nullptr, SQLITE_CHECKPOINT_TRUNCATE,
                                  nullptr, nullptr) != SQLITE_OK) {
        throw std::runtime_error("embedding_index_checkpoint_failed");
    }
}

std::string EmbeddingIndex::execution_provider() const {
    return callbacks_.execution_provider ? callbacks_.execution_provider()
                                         : "cpu";
}

bool EmbeddingIndex::model_memory_resident() const {
    return callbacks_.runtime_resident && callbacks_.runtime_resident();
}

void EmbeddingIndex::clear() {
    std::scoped_lock lock(database_mutex_);
    execute(database_, "DELETE FROM embedding_records;");
}

RuntimeTextIndex::RuntimeTextIndex(
    std::filesystem::path index_path, RuntimeTextModelContract contract,
    TextEmbeddingCallbacks callbacks)
    : index_path_(std::move(index_path)),
      contract_(std::move(contract)),
      callbacks_(std::move(callbacks)) {
    if (!index_path_.parent_path().empty()) {
        std::filesystem::create_directories(index_path_.parent_path());
    }
    if (sqlite3_open_v2(index_path_.string().c_str(), &database_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        throw std::runtime_error("runtime_text_index_open_failed");
    }
    execute(database_, "PRAGMA journal_mode=WAL;");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS runtime_text_vectors("
            "model_id TEXT NOT NULL,meme_id INTEGER NOT NULL,phrase TEXT NOT "
            "NULL,dimension INTEGER NOT NULL,values_blob BLOB NOT NULL,"
            "PRIMARY KEY(model_id,meme_id,phrase));");
}

RuntimeTextIndex::~RuntimeTextIndex() {
    release_model_memory();
    std::scoped_lock lock(mutex_);
    if (database_) {
        sqlite3_close(database_);
        database_ = nullptr;
    }
}

void RuntimeTextIndex::rebuild(
    const std::vector<std::pair<long long, std::wstring>>& documents) {
    if (!callbacks_.embed_text) {
        throw std::runtime_error("runtime_text_provider_missing");
    }
    struct Pending {
        long long meme_id = 0;
        std::string phrase;
        std::vector<float> values;
    };
    std::vector<Pending> pending;
    pending.reserve(documents.size());
    for (const auto& [meme_id, phrase] : documents) {
        if (meme_id <= 0 || phrase.empty()) {
            continue;
        }
        pending.push_back({meme_id, utf8(phrase),
                           normalized(callbacks_.embed_text(phrase),
                                      contract_.dimension)});
    }
    std::scoped_lock lock(mutex_);
    execute(database_, "BEGIN IMMEDIATE;");
    sqlite3_stmt* statement = nullptr;
    try {
        if (sqlite3_prepare_v2(
                database_,
                "DELETE FROM runtime_text_vectors WHERE model_id=?;", -1,
                &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error("runtime_text_delete_prepare_failed");
        }
        sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            throw std::runtime_error("runtime_text_delete_failed");
        }
        sqlite3_finalize(statement);
        statement = nullptr;
        if (sqlite3_prepare_v2(
                database_,
                "INSERT INTO runtime_text_vectors(model_id,meme_id,phrase,"
                "dimension,values_blob) VALUES(?,?,?,?,?);",
                -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error("runtime_text_insert_prepare_failed");
        }
        for (const auto& item : pending) {
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
            sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                              SQLITE_TRANSIENT);
            sqlite3_bind_int64(statement, 2, item.meme_id);
            sqlite3_bind_text(statement, 3, item.phrase.c_str(), -1,
                              SQLITE_TRANSIENT);
            sqlite3_bind_int64(
                statement, 4,
                static_cast<sqlite3_int64>(item.values.size()));
            sqlite3_bind_blob(
                statement, 5, item.values.data(),
                static_cast<int>(item.values.size() * sizeof(float)),
                SQLITE_TRANSIENT);
            if (sqlite3_step(statement) != SQLITE_DONE) {
                throw std::runtime_error("runtime_text_insert_failed");
            }
        }
        sqlite3_finalize(statement);
        statement = nullptr;
        execute(database_, "COMMIT;");
    } catch (...) {
        sqlite3_finalize(statement);
        execute(database_, "ROLLBACK;");
        throw;
    }
}

std::vector<EmbeddingMatch> RuntimeTextIndex::search(
    const std::wstring& text, std::size_t limit, float threshold) const {
    if (text.empty() || limit == 0 || !callbacks_.embed_text) {
        return {};
    }
    const auto query =
        normalized(callbacks_.embed_text(text), contract_.dimension);
    std::map<long long, float> best;
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT meme_id,dimension,values_blob FROM runtime_text_vectors "
            "WHERE model_id=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return {};
    }
    sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                      SQLITE_TRANSIENT);
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const auto dimension = sqlite3_column_int64(statement, 1);
        const auto bytes = sqlite3_column_bytes(statement, 2);
        const auto* values =
            static_cast<const float*>(sqlite3_column_blob(statement, 2));
        if (!values || dimension != static_cast<sqlite3_int64>(query.size()) ||
            bytes != dimension * sizeof(float)) {
            continue;
        }
        float score = 0.0F;
        for (std::size_t index = 0; index < query.size(); ++index) {
            score += query[index] * values[index];
        }
        if (score >= threshold) {
            const auto meme_id = sqlite3_column_int64(statement, 0);
            best[meme_id] = (std::max)(best[meme_id], score);
        }
    }
    sqlite3_finalize(statement);
    std::vector<EmbeddingMatch> result;
    result.reserve(best.size());
    for (const auto& [meme_id, score] : best) {
        result.push_back({meme_id, score});
    }
    std::sort(result.begin(), result.end(), [](const auto& left,
                                               const auto& right) {
        return left.score != right.score ? left.score > right.score
                                         : left.meme_id < right.meme_id;
    });
    if (result.size() > limit) {
        result.resize(limit);
    }
    return result;
}

std::size_t RuntimeTextIndex::size() const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::size_t result = 0;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT COUNT(*) FROM runtime_text_vectors WHERE model_id=?;", -1,
            &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, contract_.model_id.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            result = static_cast<std::size_t>(sqlite3_column_int64(statement, 0));
        }
    }
    sqlite3_finalize(statement);
    return result;
}

const std::string& RuntimeTextIndex::model_id() const {
    return contract_.model_id;
}

void RuntimeTextIndex::release_model_memory() {
    if (callbacks_.release_runtime) {
        callbacks_.release_runtime();
    }
}

std::string RuntimeTextIndex::execution_provider() const {
    return callbacks_.execution_provider ? callbacks_.execution_provider()
                                         : "cpu";
}

bool RuntimeTextIndex::model_memory_resident() const {
    return callbacks_.runtime_resident && callbacks_.runtime_resident();
}

RuntimeProviderDiagnostics RuntimeTextIndex::provider_diagnostics() const {
    return callbacks_.provider_diagnostics
               ? callbacks_.provider_diagnostics()
               : RuntimeProviderDiagnostics{execution_provider(), {}, {}};
}

MultimodalIndexStore::MultimodalIndexStore(
    std::filesystem::path index_path)
    : index_path_(std::move(index_path)) {
    if (!index_path_.parent_path().empty()) {
        std::filesystem::create_directories(index_path_.parent_path());
    }
    if (sqlite3_open_v2(index_path_.string().c_str(), &database_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                            SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_index_open_failed");
    }
    execute(database_, "PRAGMA journal_mode=WAL;");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS multimodal_builds("
            "build_version TEXT PRIMARY KEY,pipeline_version TEXT NOT NULL,"
            "model_contract TEXT NOT NULL,status TEXT NOT NULL,"
            "expected_items INTEGER NOT NULL DEFAULT 0,"
            "expected_namespaces INTEGER NOT NULL DEFAULT 1,"
            "owner_nonce TEXT NOT NULL DEFAULT '',"
            "heartbeat_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,"
            "build_stage TEXT NOT NULL DEFAULT '',"
            "phase_items_done INTEGER NOT NULL DEFAULT 0,"
            "phase_items_total INTEGER NOT NULL DEFAULT 0,"
            "qwen_required INTEGER NOT NULL DEFAULT 0,"
            "qwen_completed INTEGER NOT NULL DEFAULT 0,"
            "resource_state TEXT NOT NULL DEFAULT 'ready',"
            "waiting_reason TEXT NOT NULL DEFAULT '',"
            "failure_reason TEXT NOT NULL DEFAULT '',created_at TEXT NOT NULL "
            "DEFAULT CURRENT_TIMESTAMP,published_at TEXT NOT NULL DEFAULT '');");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS multimodal_vectors("
            "build_version TEXT NOT NULL,meme_id INTEGER NOT NULL,"
            "file_hash TEXT NOT NULL,namespace TEXT NOT NULL,"
            "dimension INTEGER NOT NULL,values_blob BLOB NOT NULL,"
            "PRIMARY KEY(build_version,meme_id,namespace),"
            "FOREIGN KEY(build_version) REFERENCES multimodal_builds("
            "build_version) ON DELETE CASCADE);");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS multimodal_work_items("
            "build_version TEXT NOT NULL,meme_id INTEGER NOT NULL,"
            "file_hash TEXT NOT NULL,perception_json TEXT NOT NULL,"
            "visual_dimension INTEGER NOT NULL,visual_values_blob BLOB NOT NULL,"
            "requires_vlm INTEGER NOT NULL DEFAULT 0,"
            "vlm_completed INTEGER NOT NULL DEFAULT 0,"
            "vlm_json TEXT NOT NULL DEFAULT '',"
            "completed_stage TEXT NOT NULL DEFAULT 'perception',"
            "PRIMARY KEY(build_version,meme_id),"
            "FOREIGN KEY(build_version) REFERENCES multimodal_builds("
            "build_version) ON DELETE CASCADE);");
    execute(database_,
            "CREATE TABLE IF NOT EXISTS multimodal_meta("
            "key TEXT PRIMARY KEY,value TEXT NOT NULL);");
    char* migration_error = nullptr;
    sqlite3_exec(database_,
                 "ALTER TABLE multimodal_builds ADD COLUMN expected_items "
                 "INTEGER NOT NULL DEFAULT 0;",
                 nullptr, nullptr, &migration_error);
    sqlite3_free(migration_error);
    migration_error = nullptr;
    sqlite3_exec(database_,
                 "ALTER TABLE multimodal_builds ADD COLUMN "
                 "expected_namespaces INTEGER NOT NULL DEFAULT 1;",
                 nullptr, nullptr, &migration_error);
    sqlite3_free(migration_error);
    migration_error = nullptr;
    sqlite3_exec(database_,
                 "ALTER TABLE multimodal_builds ADD COLUMN owner_nonce "
                 "TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, &migration_error);
    sqlite3_free(migration_error);
    migration_error = nullptr;
    sqlite3_exec(database_,
                 "ALTER TABLE multimodal_builds ADD COLUMN heartbeat_at "
                 "TEXT NOT NULL DEFAULT '';",
                 nullptr, nullptr, &migration_error);
    sqlite3_free(migration_error);
    for (const auto* migration : {
             "ALTER TABLE multimodal_builds ADD COLUMN build_stage TEXT NOT "
             "NULL DEFAULT '';",
             "ALTER TABLE multimodal_builds ADD COLUMN phase_items_done "
             "INTEGER NOT NULL DEFAULT 0;",
             "ALTER TABLE multimodal_builds ADD COLUMN phase_items_total "
             "INTEGER NOT NULL DEFAULT 0;",
             "ALTER TABLE multimodal_builds ADD COLUMN qwen_required INTEGER "
             "NOT NULL DEFAULT 0;",
             "ALTER TABLE multimodal_builds ADD COLUMN qwen_completed INTEGER "
             "NOT NULL DEFAULT 0;",
             "ALTER TABLE multimodal_builds ADD COLUMN resource_state TEXT NOT "
             "NULL DEFAULT 'ready';",
             "ALTER TABLE multimodal_builds ADD COLUMN waiting_reason TEXT NOT "
             "NULL DEFAULT '';",
         }) {
        migration_error = nullptr;
        sqlite3_exec(database_, migration, nullptr, nullptr, &migration_error);
        sqlite3_free(migration_error);
    }
    migration_error = nullptr;
    sqlite3_exec(database_,
                 "ALTER TABLE multimodal_work_items ADD COLUMN "
                 "completed_stage TEXT NOT NULL DEFAULT 'perception';",
                 nullptr, nullptr, &migration_error);
    sqlite3_free(migration_error);
    execute(database_, "PRAGMA foreign_keys=ON;");
    execute(database_,
            "UPDATE multimodal_builds SET status='interrupted',"
            "failure_reason='previous_process_interrupted' "
            "WHERE status='building';");
}

MultimodalIndexStore::~MultimodalIndexStore() {
    std::scoped_lock lock(mutex_);
    if (database_) {
        sqlite3_close(database_);
        database_ = nullptr;
    }
}

void MultimodalIndexStore::begin_build(
    const std::string& build_version, const std::string& pipeline_version,
    const std::string& model_contract, std::size_t expected_items,
    std::size_t expected_namespaces, const std::string& owner_nonce) {
    if (build_version.empty() || pipeline_version.empty() ||
        model_contract.empty() || expected_namespaces == 0) {
        throw std::runtime_error("invalid_multimodal_build_contract");
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "INSERT OR REPLACE INTO multimodal_builds(build_version,"
            "pipeline_version,model_contract,status,expected_items,"
            "expected_namespaces,owner_nonce,heartbeat_at,failure_reason) "
            "VALUES(?,?,?,'building',?,?,?,CURRENT_TIMESTAMP,'');",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_build_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, pipeline_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, model_contract.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 4,
                       static_cast<sqlite3_int64>(expected_items));
    sqlite3_bind_int64(statement, 5,
                       static_cast<sqlite3_int64>(expected_namespaces));
    sqlite3_bind_text(statement, 6, owner_nonce.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) {
        sqlite3_finalize(statement);
        throw std::runtime_error("multimodal_build_write_failed");
    }
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::heartbeat(const std::string& build_version,
                                     const std::string& owner_nonce) {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_builds SET heartbeat_at=CURRENT_TIMESTAMP "
            "WHERE build_version=? AND owner_nonce=? AND status='building';",
            -1, &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, owner_nonce.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::heartbeat(
    const std::string& build_version, const std::string& owner_nonce,
    const MultimodalBuildProgress& progress) {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_builds SET heartbeat_at=CURRENT_TIMESTAMP,"
            "build_stage=?,phase_items_done=?,phase_items_total=?,"
            "qwen_required=?,qwen_completed=?,resource_state=?,waiting_reason=? "
            "WHERE build_version=? AND owner_nonce=? AND status='building';",
            -1, &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(statement, 1, progress.stage.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2,
                       static_cast<sqlite3_int64>(progress.phase_items_done));
    sqlite3_bind_int64(statement, 3,
                       static_cast<sqlite3_int64>(progress.phase_items_total));
    sqlite3_bind_int64(statement, 4,
                       static_cast<sqlite3_int64>(progress.qwen_required));
    sqlite3_bind_int64(statement, 5,
                       static_cast<sqlite3_int64>(progress.qwen_completed));
    sqlite3_bind_text(statement, 6, progress.resource_state.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 7, progress.waiting_reason.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 8, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 9, owner_nonce.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::stage_perception(
    const MultimodalBuildWorkItem& item) {
    if (item.build_version.empty() || item.meme_id <= 0 ||
        item.file_hash.empty() || item.perception_json.empty() ||
        item.visual_values.empty()) {
        throw std::runtime_error("invalid_multimodal_work_item");
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "INSERT OR REPLACE INTO multimodal_work_items(build_version,"
            "meme_id,file_hash,perception_json,visual_dimension,"
            "visual_values_blob,requires_vlm,vlm_completed,vlm_json,"
            "completed_stage) VALUES(?,?,?,?,?,?,?,0,'','perception');",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_work_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, item.build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2, item.meme_id);
    sqlite3_bind_text(statement, 3, item.file_hash.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, item.perception_json.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 5,
                       static_cast<sqlite3_int64>(item.visual_values.size()));
    sqlite3_bind_blob(statement, 6, item.visual_values.data(),
                      static_cast<int>(item.visual_values.size() * sizeof(float)),
                      SQLITE_TRANSIENT);
    sqlite3_bind_int(statement, 7, item.requires_vlm ? 1 : 0);
    if (sqlite3_step(statement) != SQLITE_DONE) {
        sqlite3_finalize(statement);
        throw std::runtime_error("multimodal_work_write_failed");
    }
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::stage_vlm(const std::string& build_version,
                                     long long meme_id,
                                     const std::string& vlm_json) {
    if (build_version.empty() || meme_id <= 0 || vlm_json.empty()) {
        throw std::runtime_error("invalid_multimodal_vlm_checkpoint");
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_work_items SET vlm_completed=1,vlm_json=?,"
            "completed_stage='complex_understanding' "
            "WHERE build_version=? AND meme_id=? AND requires_vlm=1;",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_vlm_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, vlm_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 3, meme_id);
    if (sqlite3_step(statement) != SQLITE_DONE || sqlite3_changes(database_) != 1) {
        sqlite3_finalize(statement);
        throw std::runtime_error("multimodal_vlm_write_failed");
    }
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::stage_fusion_complete(
    const std::string& build_version, long long meme_id) {
    if (build_version.empty() || meme_id <= 0) {
        throw std::runtime_error("invalid_multimodal_fusion_checkpoint");
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_work_items SET completed_stage='semantic_fusion' "
            "WHERE build_version=? AND meme_id=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_fusion_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2, meme_id);
    if (sqlite3_step(statement) != SQLITE_DONE || sqlite3_changes(database_) != 1) {
        sqlite3_finalize(statement);
        throw std::runtime_error("multimodal_fusion_write_failed");
    }
    sqlite3_finalize(statement);
}

std::optional<MultimodalBuildWorkItem> MultimodalIndexStore::work_item(
    const std::string& build_version, long long meme_id) const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT file_hash,perception_json,visual_dimension,"
            "visual_values_blob,requires_vlm,vlm_completed,vlm_json,"
            "completed_stage FROM "
            "multimodal_work_items WHERE build_version=? AND meme_id=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2, meme_id);
    std::optional<MultimodalBuildWorkItem> result;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        MultimodalBuildWorkItem item;
        item.build_version = build_version;
        item.meme_id = meme_id;
        const auto* hash = sqlite3_column_text(statement, 0);
        const auto* perception = sqlite3_column_text(statement, 1);
        const auto dimension = sqlite3_column_int64(statement, 2);
        const auto bytes = sqlite3_column_bytes(statement, 3);
        const auto* values = static_cast<const float*>(sqlite3_column_blob(statement, 3));
        item.file_hash = hash ? reinterpret_cast<const char*>(hash) : "";
        item.perception_json =
            perception ? reinterpret_cast<const char*>(perception) : "";
        if (values && dimension > 0 && bytes == dimension * sizeof(float)) {
            item.visual_values.assign(values, values + dimension);
        }
        item.requires_vlm = sqlite3_column_int(statement, 4) != 0;
        item.vlm_completed = sqlite3_column_int(statement, 5) != 0;
        const auto* vlm = sqlite3_column_text(statement, 6);
        item.vlm_json = vlm ? reinterpret_cast<const char*>(vlm) : "";
        const auto* completed_stage = sqlite3_column_text(statement, 7);
        item.completed_stage = completed_stage
                                   ? reinterpret_cast<const char*>(completed_stage)
                                   : "";
        result = std::move(item);
    }
    sqlite3_finalize(statement);
    return result;
}

std::optional<MultimodalBuildProgress> MultimodalIndexStore::build_progress(
    const std::string& build_version) const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT build_stage,phase_items_done,phase_items_total,"
            "qwen_required,qwen_completed,resource_state,waiting_reason FROM "
            "multimodal_builds WHERE build_version=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    std::optional<MultimodalBuildProgress> result;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        MultimodalBuildProgress progress;
        const auto* stage = sqlite3_column_text(statement, 0);
        progress.stage = stage ? reinterpret_cast<const char*>(stage) : "";
        progress.phase_items_done =
            static_cast<std::size_t>(sqlite3_column_int64(statement, 1));
        progress.phase_items_total =
            static_cast<std::size_t>(sqlite3_column_int64(statement, 2));
        progress.qwen_required =
            static_cast<std::size_t>(sqlite3_column_int64(statement, 3));
        progress.qwen_completed =
            static_cast<std::size_t>(sqlite3_column_int64(statement, 4));
        const auto* resource_state = sqlite3_column_text(statement, 5);
        const auto* waiting_reason = sqlite3_column_text(statement, 6);
        progress.resource_state = resource_state
                                      ? reinterpret_cast<const char*>(resource_state)
                                      : "";
        progress.waiting_reason = waiting_reason
                                      ? reinterpret_cast<const char*>(waiting_reason)
                                      : "";
        result = std::move(progress);
    }
    sqlite3_finalize(statement);
    return result;
}

void MultimodalIndexStore::stage(const MultimodalEmbeddingRecord& record) {
    if (record.meme_id <= 0 || record.file_hash.empty() ||
        record.build_version.empty() || record.name_space.empty() ||
        record.values.empty()) {
        throw std::runtime_error("invalid_multimodal_record");
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "INSERT OR REPLACE INTO multimodal_vectors(build_version,meme_id,"
            "file_hash,namespace,dimension,values_blob) VALUES(?,?,?,?,?,?);",
            -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("multimodal_stage_prepare_failed");
    }
    sqlite3_bind_text(statement, 1, record.build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 2, record.meme_id);
    sqlite3_bind_text(statement, 3, record.file_hash.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 4, record.name_space.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_int64(statement, 5,
                       static_cast<sqlite3_int64>(record.values.size()));
    sqlite3_bind_blob(statement, 6, record.values.data(),
                      static_cast<int>(record.values.size() * sizeof(float)),
                      SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) {
        sqlite3_finalize(statement);
        throw std::runtime_error("multimodal_stage_failed");
    }
    sqlite3_finalize(statement);
}

bool MultimodalIndexStore::publish(const std::string& build_version) {
    std::scoped_lock lock(mutex_);
    execute(database_, "BEGIN IMMEDIATE;");
    sqlite3_stmt* statement = nullptr;
    bool complete = false;
    bool strict_contract = false;
    std::string failure_reason = "namespace_contract_incomplete";
    if (sqlite3_prepare_v2(
            database_,
            "SELECT COUNT(*) FROM multimodal_work_items WHERE build_version=? "
            "AND requires_vlm=1 AND vlm_completed=0;",
            -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW &&
            sqlite3_column_int64(statement, 0) != 0) {
            failure_reason = "vlm_contract_incomplete";
        }
    }
    sqlite3_finalize(statement);
    statement = nullptr;
    if (failure_reason == "vlm_contract_incomplete") {
        complete = false;
    }
    if (sqlite3_prepare_v2(
            database_,
            "SELECT b.expected_items,b.expected_namespaces,"
            "COUNT(v.meme_id),COUNT(DISTINCT v.meme_id) "
            "FROM multimodal_builds b LEFT JOIN multimodal_vectors v ON "
            "v.build_version=b.build_version WHERE b.build_version=? AND "
            "b.status='building' GROUP BY b.expected_items,b.expected_namespaces;",
            -1, &statement, nullptr) == SQLITE_OK &&
        failure_reason != "vlm_contract_incomplete") {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const auto expected = sqlite3_column_int64(statement, 0);
            const auto expected_namespaces = sqlite3_column_int64(statement, 1);
            const auto records = sqlite3_column_int64(statement, 2);
            const auto items = sqlite3_column_int64(statement, 3);
            strict_contract = expected > 0;
            complete = expected == 0 ||
                       (items == expected &&
                        records == expected * expected_namespaces);
        }
    }
    sqlite3_finalize(statement);
    statement = nullptr;
    if (complete && strict_contract && sqlite3_prepare_v2(
                        database_,
                        "SELECT COUNT(*) FROM (SELECT meme_id FROM "
                        "multimodal_vectors WHERE build_version=? GROUP BY "
                        "meme_id HAVING COUNT(*)<> (SELECT expected_namespaces "
                        "FROM multimodal_builds WHERE build_version=?) OR "
                        "COUNT(DISTINCT namespace)<>COUNT(*) OR "
                        "COUNT(DISTINCT file_hash)<>1 OR MIN(file_hash)='');",
                        -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        complete = sqlite3_step(statement) == SQLITE_ROW &&
                   sqlite3_column_int64(statement, 0) == 0;
    }
    sqlite3_finalize(statement);
    statement = nullptr;
    if (complete && strict_contract && sqlite3_prepare_v2(
                        database_,
                        "SELECT COUNT(*) FROM (SELECT namespace FROM "
                        "multimodal_vectors WHERE build_version=? GROUP BY "
                        "namespace HAVING COUNT(DISTINCT dimension)<>1 OR "
                        "MIN(dimension)<=0 OR COUNT(*)<>(SELECT expected_items "
                        "FROM multimodal_builds WHERE build_version=?));",
                        -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        complete = sqlite3_step(statement) == SQLITE_ROW &&
                   sqlite3_column_int64(statement, 0) == 0;
        if (!complete) {
            failure_reason = "dimension_contract_inconsistent";
        }
    }
    sqlite3_finalize(statement);
    statement = nullptr;
    if (!complete) {
        if (sqlite3_prepare_v2(
                database_,
                "UPDATE multimodal_builds SET status='failed',failure_reason=? "
                "WHERE build_version=? AND status='building';",
                -1, &statement, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(statement, 1, failure_reason.c_str(), -1,
                              SQLITE_TRANSIENT);
            sqlite3_bind_text(statement, 2, build_version.c_str(), -1,
                              SQLITE_TRANSIENT);
            sqlite3_step(statement);
        }
        sqlite3_finalize(statement);
        execute(database_, "COMMIT;");
        return false;
    }
    try {
        if (sqlite3_prepare_v2(
                database_,
                "UPDATE multimodal_builds SET status='ready',published_at="
                "CURRENT_TIMESTAMP WHERE build_version=? AND status="
                "'building';",
                -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error("multimodal_publish_prepare_failed");
        }
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) != SQLITE_DONE ||
            sqlite3_changes(database_) != 1) {
            sqlite3_finalize(statement);
            throw std::runtime_error("multimodal_publish_invalid_build");
        }
        sqlite3_finalize(statement);
        statement = nullptr;
        if (sqlite3_prepare_v2(
                database_,
                "INSERT OR REPLACE INTO multimodal_meta(key,value) VALUES("
                "'active_version',?);",
                -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error("multimodal_active_prepare_failed");
        }
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) != SQLITE_DONE) {
            sqlite3_finalize(statement);
            throw std::runtime_error("multimodal_active_write_failed");
        }
        sqlite3_finalize(statement);
        execute(database_, "COMMIT;");
        return true;
    } catch (...) {
        if (statement) {
            sqlite3_finalize(statement);
        }
        execute(database_, "ROLLBACK;");
        return false;
    }
}

std::string MultimodalIndexStore::build_status(
    const std::string& build_version) const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(database_,
                           "SELECT status FROM multimodal_builds WHERE "
                           "build_version=? LIMIT 1;",
                           -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* text = sqlite3_column_text(statement, 0);
            value = text ? reinterpret_cast<const char*>(text) : "";
        }
    }
    sqlite3_finalize(statement);
    return value;
}

std::string MultimodalIndexStore::build_failure_reason(
    const std::string& build_version) const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(database_,
                           "SELECT failure_reason FROM multimodal_builds WHERE "
                           "build_version=? LIMIT 1;",
                           -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const auto* text = sqlite3_column_text(statement, 0);
            value = text ? reinterpret_cast<const char*>(text) : "";
        }
    }
    sqlite3_finalize(statement);
    return value;
}

std::string MultimodalIndexStore::latest_build_status() const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT status FROM multimodal_builds ORDER BY rowid DESC LIMIT 1;",
            -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* text = sqlite3_column_text(statement, 0);
        value = text ? reinterpret_cast<const char*>(text) : "";
    }
    sqlite3_finalize(statement);
    return value;
}

void MultimodalIndexStore::fail_build(const std::string& build_version,
                                      const std::string& failure_reason) {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_builds SET status='failed',failure_reason=? "
            "WHERE build_version=?;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(statement, 1, failure_reason.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

void MultimodalIndexStore::cancel_build(const std::string& build_version) {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "UPDATE multimodal_builds SET status='cancelled',failure_reason="
            "'build_cancelled' WHERE build_version=? AND status='building';",
            -1, &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                      SQLITE_TRANSIENT);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

std::string MultimodalIndexStore::active_version() const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT value FROM multimodal_meta WHERE key='active_version';",
            -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* text_value = sqlite3_column_text(statement, 0);
        value = text_value ? reinterpret_cast<const char*>(text_value) : "";
    }
    sqlite3_finalize(statement);
    return value;
}

std::string MultimodalIndexStore::active_pipeline_version() const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT b.pipeline_version FROM multimodal_builds b JOIN "
            "multimodal_meta m ON m.key='active_version' AND "
            "m.value=b.build_version LIMIT 1;",
            -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* text_value = sqlite3_column_text(statement, 0);
        value = text_value ? reinterpret_cast<const char*>(text_value) : "";
    }
    sqlite3_finalize(statement);
    return value;
}

std::string MultimodalIndexStore::active_model_contract() const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT b.model_contract FROM multimodal_builds b JOIN "
            "multimodal_meta m ON m.key='active_version' AND "
            "m.value=b.build_version LIMIT 1;",
            -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* text_value = sqlite3_column_text(statement, 0);
        value = text_value ? reinterpret_cast<const char*>(text_value) : "";
    }
    sqlite3_finalize(statement);
    return value;
}

std::optional<MultimodalEmbeddingRecord> MultimodalIndexStore::get(
    long long meme_id, const std::string& name_space) const {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(
            database_,
            "SELECT v.file_hash,v.build_version,v.dimension,v.values_blob "
            "FROM multimodal_vectors v JOIN multimodal_meta m ON m.key="
            "'active_version' AND m.value=v.build_version WHERE v.meme_id=? "
            "AND v.namespace=? LIMIT 1;",
            -1, &statement, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_int64(statement, 1, meme_id);
    sqlite3_bind_text(statement, 2, name_space.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<MultimodalEmbeddingRecord> result;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        const auto dimension = sqlite3_column_int64(statement, 2);
        const auto bytes = sqlite3_column_bytes(statement, 3);
        const auto* blob = sqlite3_column_blob(statement, 3);
        if (dimension > 0 && bytes == dimension * sizeof(float) && blob) {
            MultimodalEmbeddingRecord record;
            record.meme_id = meme_id;
            record.file_hash = reinterpret_cast<const char*>(
                sqlite3_column_text(statement, 0));
            record.build_version = reinterpret_cast<const char*>(
                sqlite3_column_text(statement, 1));
            record.name_space = name_space;
            record.values.resize(static_cast<std::size_t>(dimension));
            std::memcpy(record.values.data(), blob,
                        static_cast<std::size_t>(bytes));
            result = std::move(record);
        }
    }
    sqlite3_finalize(statement);
    return result;
}

std::vector<EmbeddingMatch> MultimodalIndexStore::search(
    const std::vector<float>& query,
    const std::vector<std::string>& namespaces, std::size_t limit,
    float threshold) const {
    if (query.empty() || namespaces.empty() || limit == 0) {
        return {};
    }
    std::string active;
    {
        std::scoped_lock lock(mutex_);
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(
                database_,
                "SELECT value FROM multimodal_meta WHERE key='active_version' "
                "LIMIT 1;",
                -1, &statement, nullptr) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_ROW) {
            const auto* value = sqlite3_column_text(statement, 0);
            active = value ? reinterpret_cast<const char*>(value) : "";
        }
        sqlite3_finalize(statement);
    }
    if (active.empty()) {
        return {};
    }
    return search_build(active, query, namespaces, limit, threshold);
}

std::vector<EmbeddingMatch> MultimodalIndexStore::search_build(
    const std::string& build_version, const std::vector<float>& query,
    const std::vector<std::string>& namespaces, std::size_t limit,
    float threshold) const {
    if (build_version.empty() || query.empty() || namespaces.empty() ||
        limit == 0) {
        return {};
    }
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    std::map<long long, float> best;
    for (const auto& name_space : namespaces) {
        if (sqlite3_prepare_v2(
                database_,
                "SELECT meme_id,dimension,values_blob FROM multimodal_vectors "
                "WHERE build_version=? AND namespace=?;",
                -1, &statement, nullptr) != SQLITE_OK) {
            continue;
        }
        sqlite3_bind_text(statement, 1, build_version.c_str(), -1,
                          SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, name_space.c_str(), -1,
                          SQLITE_TRANSIENT);
        while (sqlite3_step(statement) == SQLITE_ROW) {
            const auto dimension = sqlite3_column_int64(statement, 1);
            const auto bytes = sqlite3_column_bytes(statement, 2);
            const auto* values =
                static_cast<const float*>(sqlite3_column_blob(statement, 2));
            if (!values ||
                dimension != static_cast<sqlite3_int64>(query.size()) ||
                bytes != dimension * sizeof(float)) {
                continue;
            }
            float score = 0.0F;
            for (std::size_t index = 0; index < query.size(); ++index) {
                score += query[index] * values[index];
            }
            if (score >= threshold) {
                const auto meme_id = sqlite3_column_int64(statement, 0);
                const auto found = best.find(meme_id);
                if (found == best.end() || score > found->second) {
                    best[meme_id] = score;
                }
            }
        }
        sqlite3_finalize(statement);
        statement = nullptr;
    }
    std::vector<EmbeddingMatch> result;
    result.reserve(best.size());
    for (const auto& [meme_id, score] : best) {
        result.push_back({meme_id, score});
    }
    std::sort(result.begin(), result.end(), [](const auto& left,
                                               const auto& right) {
        return left.score != right.score ? left.score > right.score
                                         : left.meme_id < right.meme_id;
    });
    if (result.size() > limit) {
        result.resize(limit);
    }
    return result;
}

void MultimodalIndexStore::remove(long long meme_id) {
    std::scoped_lock lock(mutex_);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_,
                           "DELETE FROM multimodal_vectors WHERE meme_id=?;",
                           -1, &statement, nullptr) != SQLITE_OK) {
        return;
    }
    sqlite3_bind_int64(statement, 1, meme_id);
    sqlite3_step(statement);
    sqlite3_finalize(statement);
}

bool should_start_suggestion_index_build(
    const SuggestionIndexStartRequest& request) {
    if (!request.enabled) {
        return false;
    }
    if (request.rebuild) {
        return true;
    }
    if (request.state == "error" || request.state == "cancelled" ||
        request.state == "failed" || request.state == "interrupted") {
        return false;
    }
    if (request.state == "ready" && !request.dirty) {
        return false;
    }
    return true;
}

}  // namespace ohmymeme
