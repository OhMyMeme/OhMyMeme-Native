#include "ohmymeme/model_asset_registry.h"

#include "ohmymeme/embedding_index.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <curl/curl.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <iomanip>
#include <cstdio>

namespace ohmymeme {
namespace {

constexpr std::uint64_t kMinimumBundleSize = 3'000'000'000ULL;
constexpr std::uint64_t kMaximumBundleSize = 6'000'000'000ULL;

bool valid_sha256(const std::string& value) {
    return value.size() == 64 &&
           std::all_of(value.begin(), value.end(), [](unsigned char byte) {
               return std::isxdigit(byte) != 0;
           });
}

std::string lowercase_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char byte) {
                       return static_cast<char>(std::tolower(byte));
                   });
    return value;
}

bool valid_relative_path(const std::filesystem::path& value) {
    if (value.empty() || value.is_absolute() || value.has_root_path()) {
        return false;
    }
    return std::none_of(value.begin(), value.end(), [](const auto& part) {
        return part == L".." || part == L".";
    });
}

bool has_reparse_component(const std::filesystem::path& root,
                           const std::filesystem::path& relative) {
    auto current = root;
    const auto root_attributes = GetFileAttributesW(root.c_str());
    if (root_attributes != INVALID_FILE_ATTRIBUTES &&
        (root_attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return true;
    }
    for (const auto& part : relative) {
        current /= part;
        const auto attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return true;
        }
    }
    return false;
}

bool nonempty_strings(const std::vector<std::string>& values) {
    return !values.empty() &&
           std::all_of(values.begin(), values.end(),
                       [](const auto& value) { return !value.empty(); });
}

bool valid_provider(const std::string& value) {
    return value == "cuda" || value == "directml" || value == "cpu";
}

ModelAssetRegistryResult invalid(std::string error) {
    return {ModelAssetRegistryStatus::invalid, {}, std::move(error)};
}

std::string file_sha256(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (!input || !context ||
        EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(context);
        return {};
    }
    std::vector<char> buffer(1024 * 1024);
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
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned index = 0; index < length; ++index) {
        output << std::setw(2) << static_cast<unsigned>(digest[index]);
    }
    return output.str();
}

struct DownloadContext {
    FILE* output = nullptr;
    const std::function<bool(std::uint64_t, std::uint64_t)>* progress = nullptr;
};

std::size_t write_download(char* data, std::size_t size, std::size_t count,
                           void* opaque) {
    auto* context = static_cast<DownloadContext*>(opaque);
    return std::fwrite(data, size, count, context->output);
}

int update_download(void* opaque, curl_off_t total, curl_off_t now,
                    curl_off_t, curl_off_t) {
    const auto* context = static_cast<DownloadContext*>(opaque);
    return (*context->progress)(static_cast<std::uint64_t>((std::max)(now, 0LL)),
                                static_cast<std::uint64_t>((std::max)(total, 0LL)))
               ? 0
               : 1;
}

bool download_with_curl(
    const std::string& url, const std::filesystem::path& destination,
    const std::function<bool(std::uint64_t, std::uint64_t)>& progress) {
    FILE* output = nullptr;
    if (_wfopen_s(&output, destination.c_str(), L"wb") != 0 || !output) {
        return false;
    }
    CURL* curl = curl_easy_init();
    DownloadContext context{output, &progress};
    if (!curl) {
        std::fclose(output);
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_download);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, update_download);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    const auto result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    std::fclose(output);
    return result == CURLE_OK;
}

bool asset_matches(const std::filesystem::path& path,
                   const ModelAssetFile& file) {
    std::error_code error;
    return std::filesystem::is_regular_file(path) &&
           std::filesystem::file_size(path, error) == file.size && !error &&
           file_sha256(path) == lowercase_ascii(file.sha256);
}

std::string asset_url(const ModelAssetContract& model,
                      const ModelAssetFile& file) {
    if (!file.url.empty()) {
        return file.url;
    }
    auto result = model.source_url;
    if (!result.ends_with('/')) {
        result.push_back('/');
    }
    return result + file.path.generic_string();
}

}  // namespace

ModelAssetRegistryResult load_model_asset_registry(
    const std::filesystem::path& manifest_path) {
    if (!std::filesystem::is_regular_file(manifest_path)) {
        return {};
    }

    nlohmann::json document;
    try {
        std::ifstream input(manifest_path, std::ios::binary);
        input >> document;
    } catch (...) {
        return invalid("MODEL_ASSET_MANIFEST_INVALID");
    }

    ModelAssetRegistry registry;
    try {
        registry.schema_version = document.at("schema_version").get<int>();
        registry.pipeline_version =
            document.at("pipeline_version").get<std::string>();
        if (registry.schema_version != 1 || registry.pipeline_version.empty()) {
            return invalid("MODEL_ASSET_CONTRACT_INCOMPLETE");
        }

        for (const auto& item : document.at("models")) {
            ModelAssetContract model;
            model.role = item.at("role").get<std::string>();
            model.model_id = item.at("model_id").get<std::string>();
            model.revision = item.at("revision").get<std::string>();
            model.source_url = item.at("source_url").get<std::string>();
            model.license = item.at("license").get<std::string>();
            model.quantization = item.at("quantization").get<std::string>();
            model.inputs = item.at("inputs").get<std::vector<std::string>>();
            model.outputs =
                item.at("outputs").get<std::vector<std::string>>();
            model.providers =
                item.at("providers").get<std::vector<std::string>>();
            for (const auto& file_item : item.at("files")) {
                ModelAssetFile file;
                const auto path_text =
                    file_item.at("path").get<std::string>();
                file.path = std::filesystem::path(std::u8string(
                    reinterpret_cast<const char8_t*>(path_text.data()),
                    path_text.size()));
                file.url = file_item.value("url", std::string());
                file.size = file_item.at("size").get<std::uint64_t>();
                file.sha256 = lowercase_ascii(
                    file_item.at("sha256").get<std::string>());
                model.files.push_back(std::move(file));
            }
            registry.models.push_back(std::move(model));
        }
    } catch (...) {
        return invalid("MODEL_ASSET_CONTRACT_INCOMPLETE");
    }

    const std::array<std::string, 5> required_roles{
        "ocr", "visual", "vlm", "fusion", "runtime_text"};
    std::set<std::string> roles;
    std::ostringstream identity;
    identity << registry.pipeline_version;
    for (const auto& model : registry.models) {
        if (!roles.insert(model.role).second || model.model_id.empty() ||
            model.revision.empty() || model.license.empty() ||
            model.quantization.empty() ||
            !model.source_url.starts_with("https://") ||
            !nonempty_strings(model.inputs) || !nonempty_strings(model.outputs) ||
            !nonempty_strings(model.providers) || model.files.empty() ||
            !std::all_of(model.providers.begin(), model.providers.end(),
                         valid_provider)) {
            return invalid("MODEL_ASSET_CONTRACT_INCOMPLETE");
        }
        identity << '|' << model.role << ':' << model.model_id << '@'
                 << model.revision << ':' << model.quantization;
        for (const auto& file : model.files) {
            if (file.size == 0 || !valid_sha256(file.sha256) ||
                !valid_relative_path(file.path) ||
                (!file.url.empty() && !file.url.starts_with("https://"))) {
                return invalid("MODEL_ASSET_CONTRACT_INCOMPLETE");
            }
            if (registry.total_declared_size >
                kMaximumBundleSize - file.size) {
                return invalid("MODEL_ASSET_BUNDLE_SIZE_OUT_OF_RANGE");
            }
            registry.total_declared_size += file.size;
            identity << ':' << file.sha256 << ':' << file.url;
        }
    }
    if (roles.size() != required_roles.size() ||
        !std::all_of(required_roles.begin(), required_roles.end(),
                     [&](const auto& role) { return roles.contains(role); })) {
        return invalid("MODEL_ASSET_CONTRACT_INCOMPLETE");
    }
    if (registry.total_declared_size < kMinimumBundleSize ||
        registry.total_declared_size > kMaximumBundleSize) {
        return invalid("MODEL_ASSET_BUNDLE_SIZE_OUT_OF_RANGE");
    }
    registry.model_contract = sha256_bytes(identity.str());
    if (registry.model_contract.empty()) {
        return invalid("MODEL_ASSET_CONTRACT_HASH_FAILED");
    }
    return {ModelAssetRegistryStatus::ready, std::move(registry), {}};
}

ModelAssetRegistryResult publish_model_asset_registry(
    const std::filesystem::path& packaged_manifest,
    const std::filesystem::path& user_manifest) {
    const auto packaged = load_model_asset_registry(packaged_manifest);
    if (packaged.status != ModelAssetRegistryStatus::ready) {
        return packaged;
    }
    if (packaged_manifest == user_manifest) {
        return packaged;
    }

    std::error_code error;
    std::filesystem::create_directories(user_manifest.parent_path(), error);
    if (error) {
        return invalid("MODEL_ASSET_MANIFEST_PUBLISH_FAILED");
    }
    const auto part_path =
        std::filesystem::path(user_manifest.wstring() + L".part");
    std::filesystem::remove(part_path, error);
    error.clear();
    std::filesystem::copy_file(packaged_manifest, part_path,
                               std::filesystem::copy_options::overwrite_existing,
                               error);
    if (error) {
        std::filesystem::remove(part_path, error);
        return invalid("MODEL_ASSET_MANIFEST_PUBLISH_FAILED");
    }
    const auto staged = load_model_asset_registry(part_path);
    if (staged.status != ModelAssetRegistryStatus::ready ||
        staged.registry.model_contract != packaged.registry.model_contract) {
        std::filesystem::remove(part_path, error);
        return invalid("MODEL_ASSET_MANIFEST_PUBLISH_FAILED");
    }
    if (MoveFileExW(part_path.c_str(), user_manifest.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ==
        FALSE) {
        std::filesystem::remove(part_path, error);
        return invalid("MODEL_ASSET_MANIFEST_PUBLISH_FAILED");
    }
    return load_model_asset_registry(user_manifest);
}

ModelAssetValidationResult validate_model_assets(
    const std::filesystem::path& model_root,
    const ModelAssetRegistry& registry) {
    for (const auto& model : registry.models) {
        for (const auto& file : model.files) {
            const auto path = model_root / file.path;
            if (has_reparse_component(model_root, file.path)) {
                return {ModelAssetValidationStatus::missing,
                        "MODEL_ASSET_PATH_UNSAFE", path};
            }
            if (!std::filesystem::is_regular_file(path)) {
                return {ModelAssetValidationStatus::missing,
                        "MODEL_ASSET_FILE_MISSING", path};
            }
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            if (error || size != file.size) {
                return {ModelAssetValidationStatus::size_mismatch,
                        "MODEL_ASSET_SIZE_MISMATCH", path};
            }
            if (file_sha256(path) != lowercase_ascii(file.sha256)) {
                return {ModelAssetValidationStatus::hash_mismatch,
                        "MODEL_ASSET_HASH_MISMATCH", path};
            }
        }
    }
    return {ModelAssetValidationStatus::ready, {}, {}};
}

ModelAssetValidationCache::ModelAssetValidationCache(
    ModelAssetValidator validator)
    : validator_(validator ? std::move(validator) : validate_model_assets) {}

ModelAssetValidationResult ModelAssetValidationCache::refresh(
    const std::filesystem::path& model_root,
    const ModelAssetRegistry& registry) {
    auto result = validator_(model_root, registry);
    std::scoped_lock lock(mutex_);
    result_ = result;
    valid_ = true;
    return result_;
}

ModelAssetValidationResult ModelAssetValidationCache::snapshot() const {
    std::scoped_lock lock(mutex_);
    return valid_ ? result_ : ModelAssetValidationResult{};
}

void ModelAssetValidationCache::invalidate() {
    std::scoped_lock lock(mutex_);
    result_ = {};
    valid_ = false;
}

ModelAssetActivationDecision evaluate_model_asset_activation(
    ModelAssetRegistryStatus registry_status,
    ModelAssetValidationStatus validation_status, bool providers_configured) {
    if (registry_status == ModelAssetRegistryStatus::not_configured) {
        return {false, "MODEL_ASSET_NOT_CONFIGURED"};
    }
    if (registry_status != ModelAssetRegistryStatus::ready) {
        return {false, "MODEL_ASSET_MANIFEST_INVALID"};
    }
    if (validation_status != ModelAssetValidationStatus::ready) {
        return {false, "MODEL_ASSET_VALIDATION_FAILED"};
    }
    if (!providers_configured) {
        return {false, "MODEL_ASSET_PROVIDER_NOT_CONFIGURED"};
    }
    return {true, {}};
}

ModelIndexBuildPlan plan_model_index_build(
    ModelAssetRegistryStatus registry_status,
    ModelAssetValidationStatus validation_status, bool providers_configured) {
    const auto activation = evaluate_model_asset_activation(
        registry_status, validation_status, providers_configured);
    return {true, activation.may_publish, activation.error};
}

ModelAssetProvisioner::ModelAssetProvisioner(
    std::filesystem::path model_root, ModelAssetRegistry registry,
    ModelAssetDownload download)
    : model_root_(std::move(model_root)),
      registry_(std::move(registry)),
      download_(download ? std::move(download) : download_with_curl) {}

ModelAssetProvisioner::~ModelAssetProvisioner() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool ModelAssetProvisioner::start() {
    std::scoped_lock lock(mutex_);
    if (active_ || registry_.models.empty()) {
        return false;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    cancel_requested_ = false;
    active_ = true;
    progress_ = {ModelAssetProvisionStatus::downloading, 0,
                 registry_.total_declared_size, {}, {}};
    worker_ = std::thread(&ModelAssetProvisioner::run, this);
    return true;
}

void ModelAssetProvisioner::cancel() { cancel_requested_ = true; }

bool ModelAssetProvisioner::wait(std::chrono::milliseconds timeout) {
    {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, timeout, [&] { return !active_; })) {
            return false;
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    return true;
}

ModelAssetProvisionProgress ModelAssetProvisioner::progress() const {
    std::scoped_lock lock(mutex_);
    return progress_;
}

void ModelAssetProvisioner::remove_assets() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
    for (const auto& model : registry_.models) {
        for (const auto& file : model.files) {
            if (has_reparse_component(model_root_, file.path)) {
                continue;
            }
            std::error_code error;
            std::filesystem::remove(model_root_ / file.path, error);
            std::filesystem::remove(
                std::filesystem::path((model_root_ / file.path).wstring() +
                                      L".part"),
                error);
        }
    }
}

void ModelAssetProvisioner::run() {
    std::uint64_t completed = 0;
    std::string failure;
    for (const auto& model : registry_.models) {
        for (const auto& file : model.files) {
            const auto final_path = model_root_ / file.path;
            const auto part_path =
                std::filesystem::path(final_path.wstring() + L".part");
            if (cancel_requested_) {
                failure = "cancelled";
                break;
            }
            if (has_reparse_component(model_root_, file.path)) {
                failure = "MODEL_ASSET_PATH_UNSAFE";
                break;
            }
            if (asset_matches(final_path, file)) {
                completed += file.size;
                std::scoped_lock lock(mutex_);
                progress_.bytes_done = completed;
                continue;
            }
            std::error_code error;
            std::filesystem::create_directories(final_path.parent_path(), error);
            if (error || has_reparse_component(model_root_, file.path)) {
                failure = "MODEL_ASSET_PATH_UNSAFE";
                break;
            }
            std::filesystem::remove(part_path, error);
            {
                std::scoped_lock lock(mutex_);
                progress_.current_file = file.path.generic_string();
            }
            const auto downloaded = download_(
                asset_url(model, file), part_path,
                [&](std::uint64_t now, std::uint64_t) {
                    std::scoped_lock lock(mutex_);
                    progress_.bytes_done =
                        completed + (std::min)(now, file.size);
                    return !cancel_requested_;
                });
            if (cancel_requested_) {
                failure = "cancelled";
            } else if (!downloaded) {
                failure = "MODEL_ASSET_DOWNLOAD_FAILED";
            } else {
                {
                    std::scoped_lock lock(mutex_);
                    progress_.status = ModelAssetProvisionStatus::validating;
                }
                if (!asset_matches(part_path, file)) {
                    failure = "MODEL_ASSET_HASH_MISMATCH";
                } else if (MoveFileExW(part_path.c_str(), final_path.c_str(),
                                       MOVEFILE_REPLACE_EXISTING |
                                           MOVEFILE_WRITE_THROUGH) == FALSE) {
                    failure = "MODEL_ASSET_PUBLISH_FAILED";
                } else {
                    completed += file.size;
                    std::scoped_lock lock(mutex_);
                    progress_.status = ModelAssetProvisionStatus::downloading;
                    progress_.bytes_done = completed;
                }
            }
            if (!failure.empty()) {
                std::filesystem::remove(part_path, error);
                break;
            }
        }
        if (!failure.empty()) {
            break;
        }
    }
    {
        std::scoped_lock lock(mutex_);
        progress_.status = failure == "cancelled"
                               ? ModelAssetProvisionStatus::cancelled
                               : (failure.empty()
                                      ? ModelAssetProvisionStatus::ready
                                      : ModelAssetProvisionStatus::error);
        progress_.error = failure == "cancelled" ? std::string() : failure;
        progress_.current_file.clear();
        if (failure.empty()) {
            progress_.bytes_done = progress_.bytes_total;
        }
        active_ = false;
    }
    changed_.notify_all();
}

}  // namespace ohmymeme
