#include "ohmymeme/migration.h"

#include "ohmymeme/settings_api.h"

#include <sqlite3.h>

#include <windows.h>
#include <tlhelp32.h>

#include <openssl/evp.h>

#include <array>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ohmymeme {
namespace {

constexpr std::array<const char*, 7> kTables = {
    "memes",          "tags",      "meme_tags", "collections",
    "meme_collections", "favorites", "recent_uses",
};

std::string path_utf8(const std::filesystem::path& path) {
    const auto wide = path.wstring();
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                         static_cast<int>(wide.size()), nullptr,
                                         0, nullptr, nullptr);
    if (size <= 0) {
        throw std::runtime_error("failed to encode migration path");
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

class SqliteConnection {
public:
    SqliteConnection(const std::filesystem::path& path, int flags) {
        const auto encoded = path_utf8(path);
        if (sqlite3_open_v2(encoded.c_str(), &connection_, flags, nullptr) !=
            SQLITE_OK) {
            const std::string message =
                connection_ != nullptr ? sqlite3_errmsg(connection_)
                                       : "unknown SQLite error";
            sqlite3_close(connection_);
            connection_ = nullptr;
            throw std::runtime_error("failed to open migration database: " +
                                     message);
        }
    }

    ~SqliteConnection() { sqlite3_close(connection_); }
    SqliteConnection(const SqliteConnection&) = delete;
    SqliteConnection& operator=(const SqliteConnection&) = delete;
    sqlite3* get() const { return connection_; }

private:
    sqlite3* connection_ = nullptr;
};

void backup_database(const std::filesystem::path& source,
                     const std::filesystem::path& destination) {
    SqliteConnection input(source, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
    SqliteConnection output(destination,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                SQLITE_OPEN_FULLMUTEX);
    sqlite3_backup* backup =
        sqlite3_backup_init(output.get(), "main", input.get(), "main");
    if (backup == nullptr) {
        throw std::runtime_error("failed to initialize SQLite backup");
    }
    int result = SQLITE_OK;
    do {
        result = sqlite3_backup_step(backup, 128);
        if (result == SQLITE_BUSY || result == SQLITE_LOCKED) {
            sqlite3_sleep(20);
        }
    } while (result == SQLITE_OK || result == SQLITE_BUSY ||
             result == SQLITE_LOCKED);
    const int finish_result = sqlite3_backup_finish(backup);
    if (result != SQLITE_DONE || finish_result != SQLITE_OK) {
        throw std::runtime_error("SQLite backup did not complete");
    }
}

long long table_count(sqlite3* connection, const char* table) {
    const std::string sql = "SELECT COUNT(*) FROM " + std::string(table);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(connection, sql.c_str(), -1, &statement, nullptr) !=
        SQLITE_OK) {
        throw std::runtime_error("failed to prepare migration count");
    }
    const int step = sqlite3_step(statement);
    const auto count =
        step == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : -1;
    sqlite3_finalize(statement);
    if (step != SQLITE_ROW) {
        throw std::runtime_error("failed to read migration count");
    }
    return count;
}

nlohmann::json validate_database(const std::filesystem::path& source,
                                 const std::filesystem::path& destination) {
    SqliteConnection input(source, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
    SqliteConnection output(destination,
                            SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
    nlohmann::json counts = nlohmann::json::object();
    for (const auto* table : kTables) {
        const auto source_count = table_count(input.get(), table);
        const auto destination_count = table_count(output.get(), table);
        if (source_count != destination_count) {
            throw std::runtime_error("database row count mismatch");
        }
        counts[table] = source_count;
    }
    return counts;
}

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("failed to open migration file for hashing");
    }
    using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("failed to initialize SHA-256");
    }
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto size = input.gcount();
        if (size > 0 &&
            EVP_DigestUpdate(context.get(), buffer.data(),
                             static_cast<std::size_t>(size)) != 1) {
            throw std::runtime_error("failed to update SHA-256");
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_size) != 1) {
        throw std::runtime_error("failed to finish SHA-256");
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < digest_size; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

long long copy_and_validate_tree(const std::filesystem::path& source,
                                 const std::filesystem::path& destination) {
    if (!std::filesystem::exists(source)) {
        return 0;
    }
    std::filesystem::create_directories(destination);
    long long files = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(source)) {
        const auto relative = std::filesystem::relative(entry.path(), source);
        const auto target = destination / relative;
        if (entry.is_directory()) {
            std::filesystem::create_directories(target);
            continue;
        }
        if (!entry.is_regular_file()) {
            continue;
        }
        std::filesystem::create_directories(target.parent_path());
        std::filesystem::copy_file(entry.path(), target,
                                   std::filesystem::copy_options::overwrite_existing);
        if (sha256_file(entry.path()) != sha256_file(target)) {
            throw std::runtime_error("copied file hash mismatch");
        }
        ++files;
    }
    return files;
}

long long copy_and_validate_file(const std::filesystem::path& source,
                                 const std::filesystem::path& destination) {
    if (!std::filesystem::exists(source)) {
        return 0;
    }
    std::filesystem::create_directories(destination.parent_path());
    std::filesystem::copy_file(source, destination,
                               std::filesystem::copy_options::overwrite_existing);
    if (sha256_file(source) != sha256_file(destination)) {
        throw std::runtime_error("copied file hash mismatch");
    }
    return 1;
}

std::string timestamp_utc() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm value{};
    gmtime_s(&value, &time);
    std::ostringstream output;
    output << std::put_time(&value, "%Y-%m-%dT%H:%M:%SZ");
    return output.str();
}

void write_json(const std::filesystem::path& path,
                const nlohmann::json& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("failed to write migration evidence");
    }
    output << value.dump(2);
    if (!output) {
        throw std::runtime_error("failed to finish migration evidence");
    }
}

}  // namespace

bool legacy_app_running() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool running = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"OhMyMeme.exe") == 0 &&
                entry.th32ProcessID != GetCurrentProcessId()) {
                running = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return running;
}

bool legacy_migration_available(const MigrationOptions& options) {
    return std::filesystem::is_regular_file(options.source_data / "memes.db") &&
           !std::filesystem::exists(options.destination_data) &&
           !std::filesystem::exists(options.destination_config);
}

nlohmann::json migrate_legacy_data(const MigrationOptions& options,
                                   bool confirmed) {
    if (!confirmed) {
        return {{"status", "confirmation_required"}};
    }
    const auto running = options.source_app_running
                             ? options.source_app_running()
                             : legacy_app_running();
    if (running) {
        return {{"status", "source_app_running"}};
    }
    if (std::filesystem::exists(options.destination_data)) {
        if (std::filesystem::exists(options.destination_data /
                                    "migration.json")) {
            return {{"status", "already_migrated"}};
        }
        return {{"status", "destination_conflict"}};
    }
    if (std::filesystem::exists(options.destination_config)) {
        return {{"status", "destination_conflict"}};
    }

    auto staging = options.destination_data.parent_path() /
                   (options.destination_data.filename().wstring() +
                    L".migration-staging");
    std::error_code cleanup_error;
    std::filesystem::remove_all(staging, cleanup_error);
    bool activated = false;
    try {
        if (!std::filesystem::exists(options.source_data / "memes.db")) {
            throw std::runtime_error("legacy database is missing");
        }
        std::filesystem::create_directories(staging);
        backup_database(options.source_data / "memes.db", staging / "memes.db");
        const auto counts = validate_database(options.source_data / "memes.db",
                                              staging / "memes.db");

        long long file_count = 0;
        file_count += copy_and_validate_tree(options.source_data / "cache",
                                             staging / "cache");
        file_count += copy_and_validate_tree(options.source_data / "thumbnails",
                                             staging / "thumbnails");
        file_count += copy_and_validate_tree(options.source_data / ".adb",
                                             staging / ".adb");
        file_count += copy_and_validate_file(options.source_data /
                                                 "meme-index.json",
                                             staging / "meme-index.json");

        const auto staged_config = staging / ".migration-config" / "config.json";
        SettingsStore source_settings(options.source_config,
                                      options.legacy_machine_id);
        SettingsStore destination_settings(staged_config,
                                           options.legacy_machine_id);
        destination_settings.update(source_settings.get());

        const nlohmann::json evidence = {
            {"status", "complete"},
            {"completed_at", timestamp_utc()},
            {"source_data", path_utf8(options.source_data)},
            {"database_counts", counts},
            {"validated_files", file_count},
        };
        write_json(staging / "migration.json", evidence);

        std::filesystem::rename(staging, options.destination_data);
        activated = true;
        std::error_code directory_error;
        std::filesystem::create_directories(
            options.destination_config.parent_path(), directory_error);
        if (directory_error) {
            throw std::runtime_error("failed to create Native config directory");
        }
        const auto activated_config =
            options.destination_data / ".migration-config" / "config.json";
        if (!MoveFileExW(activated_config.c_str(),
                         options.destination_config.c_str(),
                         MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("failed to activate Native config");
        }
        std::filesystem::remove_all(options.destination_data /
                                    ".migration-config");
        return evidence;
    } catch (const std::exception& error) {
        if (activated) {
            std::filesystem::remove_all(options.destination_data, cleanup_error);
        } else {
            std::filesystem::remove_all(staging, cleanup_error);
        }
        return {{"status", "error"}, {"error", error.what()}};
    }
}

}  // namespace ohmymeme
