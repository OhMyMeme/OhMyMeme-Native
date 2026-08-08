#pragma once

#include "ohmymeme/bridge_dispatcher.h"

#include <chrono>
#include <filesystem>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ohmymeme {

class Database;

using WechatRefreshCallback = std::function<void()>;
using WechatDirectorySelector = std::function<std::filesystem::path()>;
using WechatDownloadCallback =
    std::function<std::vector<unsigned char>(std::string_view)>;

struct WechatRawKey {
    std::vector<unsigned char> key;
    std::vector<unsigned char> salt;
};

// Restores one version-scoped WCDB raw-key buffer without exposing it to logs.
std::optional<WechatRawKey> decode_wechat_raw_key(
    const std::vector<unsigned char>& encoded,
    const std::vector<unsigned char>& mask);

// Validates and decrypts one direct or AES-protected WeChat sticker response.
std::optional<std::vector<unsigned char>> decode_wechat_sticker_resource(
    std::string_view expected_md5, std::string_view url,
    std::string_view aes_key,
    const std::vector<unsigned char>& bytes);

// Retries a fresh WeChat resource download before reporting final failure.
std::optional<std::vector<unsigned char>> fetch_wechat_sticker_with_retry(
    std::string_view expected_md5, std::string_view url,
    std::string_view aes_key, const WechatDownloadCallback& download,
    std::size_t max_attempts = 3,
    std::chrono::milliseconds retry_delay = std::chrono::milliseconds(150));

// Read-only probe for locally discoverable WeChat sticker storage.
BridgeDispatcher::Json inspect_wechat_environment(
    const std::filesystem::path& user_root = {});

// Lists directly readable sticker files without decrypting or modifying WeChat data.
BridgeDispatcher::Json list_wechat_stickers(const std::filesystem::path& user_root);

// Parses a version-scoped read-only runtime snapshot without touching WeChat.
BridgeDispatcher::Json parse_wechat_runtime_snapshot(std::string_view snapshot);

// Reports whether the runtime layout has been verified for this WeChat build.
bool wechat_runtime_version_supported(std::string_view version);

// Reports whether a WeChat 4.x build may use the read-only generic scan.
bool wechat_runtime_generic_scan_supported(std::string_view version);

// Applies account and Persist evidence to one read-only runtime snapshot.
BridgeDispatcher::Json reconcile_wechat_runtime_mapping(
    const BridgeDispatcher::Json& runtime_snapshot,
    const std::vector<std::string>& persist_md5s, bool account_matched,
    bool persist_accessible, bool completeness_proven);

// Applies one already-decrypted SQLite page from a WAL frame to a temporary copy.
bool apply_wechat_wal_page(std::vector<unsigned char>& database_bytes,
                           std::uint32_t page_number,
                           std::span<const unsigned char> page_bytes);

// Selects the current favorite order while tolerating WeChat row-type changes.
std::vector<std::string> select_wechat_sticker_order(
    const std::vector<std::string>& favorite_order,
    const std::vector<std::pair<int, std::string>>& indexed_rows);

// Merges a database snapshot with newer read-only runtime mappings.
BridgeDispatcher::Json merge_wechat_sticker_snapshots(
    const BridgeDispatcher::Json& database_snapshot,
    const BridgeDispatcher::Json& runtime_snapshot);

// Keeps runtime mappings that are present in WeChat's local sticker cache.
BridgeDispatcher::Json filter_wechat_runtime_snapshot_to_persist(
    const BridgeDispatcher::Json& runtime_snapshot,
    const std::filesystem::path& user_root, bool account_matched = true,
    bool completeness_proven = true);

// Validates one CDN response before it may enter the import staging directory.
BridgeDispatcher::Json validate_wechat_sticker_resource(
    std::string_view expected_md5, std::string_view url,
    const std::vector<unsigned char>& bytes);

// Reconciles the read-only source snapshot and imports newly discovered files.
BridgeDispatcher::Json sync_wechat_stickers(
    const std::filesystem::path& user_root, Database& database,
    const std::filesystem::path& cache_directory);

// Imports the verified WeChat sticker snapshot into an isolated Native store.
BridgeDispatcher::Json import_wechat_stickers(
    const std::filesystem::path& user_root, Database& database,
    const std::filesystem::path& cache_directory);

// Binds the settings-window read-only WeChat probe API.
void bind_wechat_probe_api(BridgeDispatcher& bridge, Database& database,
                           const std::filesystem::path& cache_directory,
                           WechatRefreshCallback refresh_main = {},
                           WechatDirectorySelector select_directory = {});

}  // namespace ohmymeme
