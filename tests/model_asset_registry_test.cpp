#include "ohmymeme/model_asset_registry.h"
#include "ohmymeme/embedding_index.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <chrono>
#include <cstdlib>
#include <cctype>
#include <thread>

namespace {

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
}

std::string uppercase(std::string value) {
    for (auto& byte : value) {
        byte = static_cast<char>(
            std::toupper(static_cast<unsigned char>(byte)));
    }
    return value;
}

bool create_junction(const std::filesystem::path& link,
                     const std::filesystem::path& target) {
    const auto command = std::wstring(L"cmd.exe /d /c mklink /J \"") +
                         link.wstring() + L"\" \"" +
                         target.wstring() + L"\" >nul";
    return _wsystem(command.c_str()) == 0;
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      "ohmymeme-model-asset-registry-test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const auto missing = ohmymeme::load_model_asset_registry(
        root / "missing-model-assets.json");
    if (missing.status != ohmymeme::ModelAssetRegistryStatus::not_configured ||
        missing.error != "MODEL_ASSET_NOT_CONFIGURED") {
        std::cerr << "missing registry did not fail closed\n";
        return 1;
    }

    const auto production = ohmymeme::load_model_asset_registry(
        std::filesystem::path(TEST_MODEL_RESOURCE_ROOT) / "model-assets.json");
    if (production.status != ohmymeme::ModelAssetRegistryStatus::ready ||
        production.registry.total_declared_size < 3'000'000'000ULL ||
        production.registry.total_declared_size > 6'000'000'000ULL ||
        production.registry.models.size() != 5) {
        std::cerr << "production multimodal asset contract is invalid: "
                  << production.error << '\n';
        return 17;
    }
    for (const auto& model : production.registry.models) {
        for (const auto& file : model.files) {
            if (!file.url.starts_with("https://")) {
                std::cerr << "production model asset lacks an explicit URL\n";
                return 18;
            }
        }
    }

    const auto manifest = root / "model-assets.json";
    write_text(manifest, R"json({
  "schema_version": 1,
  "pipeline_version": "multimodal-v2",
  "models": [
    {"role":"ocr","model_id":"pp-ocr-v5-server","revision":"rev-1","source_url":"https://models.example/ocr","license":"Apache-2.0","quantization":"fp32","files":[{"path":"ocr/det.onnx","url":"https://models.example/det/inference.onnx","size":350000000,"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},{"path":"ocr/rec.onnx","url":"https://models.example/rec/inference.onnx","size":350000000,"sha256":"abababababababababababababababababababababababababababababababab"}],"inputs":["x"],"outputs":["sigmoid_0.tmp_0"],"providers":["cuda","directml","cpu"]},
    {"role":"visual","model_id":"siglip2-so400m","revision":"rev-2","source_url":"https://models.example/visual","license":"Apache-2.0","quantization":"int8","files":[{"path":"visual.onnx","size":900000000,"sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}],"inputs":["pixel_values"],"outputs":["image_embeds"],"providers":["cuda","directml","cpu"]},
    {"role":"vlm","model_id":"qwen3-vl-4b","revision":"rev-3","source_url":"https://models.example/vlm","license":"Apache-2.0","quantization":"int4","files":[{"path":"vlm.onnx","size":1800000000,"sha256":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"}],"inputs":["image","input_ids"],"outputs":["logits"],"providers":["cuda","directml","cpu"]},
    {"role":"fusion","model_id":"bge-m3","revision":"rev-4","source_url":"https://models.example/fusion","license":"MIT","quantization":"int8","files":[{"path":"fusion.onnx","size":600000000,"sha256":"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd"}],"inputs":["input_ids"],"outputs":["sentence_embedding"],"providers":["cpu"]},
    {"role":"runtime_text","model_id":"small-zh-text","revision":"rev-5","source_url":"https://models.example/runtime","license":"Apache-2.0","quantization":"int8","files":[{"path":"runtime.onnx","size":200000000,"sha256":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"}],"inputs":["input_ids"],"outputs":["sentence_embedding"],"providers":["cpu"]}
  ]
})json");
    const auto loaded = ohmymeme::load_model_asset_registry(manifest);
    if (loaded.status != ohmymeme::ModelAssetRegistryStatus::ready ||
        loaded.registry.models.size() != 5 ||
        loaded.registry.total_declared_size != 4200000000ULL ||
        loaded.registry.model_contract.empty()) {
        std::cerr << "valid registry was rejected: " << loaded.error << '\n';
        return 2;
    }

    const auto published_root = root / "published";
    const auto published_manifest = published_root / "model-assets.json";
    const auto publish_result = ohmymeme::publish_model_asset_registry(
        manifest, published_manifest);
    if (publish_result.status != ohmymeme::ModelAssetRegistryStatus::ready ||
        publish_result.registry.model_contract != loaded.registry.model_contract ||
        !std::filesystem::is_regular_file(published_manifest) ||
        std::filesystem::exists(published_manifest.wstring() + L".part")) {
        std::cerr << "packaged registry was not atomically published\n";
        return 19;
    }
    const auto published_before =
        ohmymeme::load_model_asset_registry(published_manifest);
    const auto invalid_packaged = root / "invalid-packaged.json";
    write_text(invalid_packaged, "{\"schema_version\":1,\"models\":[]}");
    const auto rejected_publish = ohmymeme::publish_model_asset_registry(
        invalid_packaged, published_manifest);
    const auto published_after =
        ohmymeme::load_model_asset_registry(published_manifest);
    if (rejected_publish.status != ohmymeme::ModelAssetRegistryStatus::invalid ||
        published_after.status != ohmymeme::ModelAssetRegistryStatus::ready ||
        published_after.registry.model_contract !=
            published_before.registry.model_contract) {
        std::cerr << "invalid packaged registry replaced the active contract\n";
        return 20;
    }
    const auto& ocr_files = loaded.registry.models.front().files;
    if (ocr_files.size() != 2 ||
        ocr_files[0].url != "https://models.example/det/inference.onnx" ||
        ocr_files[1].url != "https://models.example/rec/inference.onnx") {
        std::cerr << "per-file model URLs were not preserved\n";
        return 16;
    }
    const auto missing_assets =
        ohmymeme::validate_model_assets(root, loaded.registry);
    if (missing_assets.status !=
            ohmymeme::ModelAssetValidationStatus::missing ||
        missing_assets.error != "MODEL_ASSET_FILE_MISSING") {
        std::cerr << "missing model files were not rejected\n";
        return 3;
    }
    const auto provider_gate = ohmymeme::evaluate_model_asset_activation(
        ohmymeme::ModelAssetRegistryStatus::ready,
        ohmymeme::ModelAssetValidationStatus::ready, false);
    if (provider_gate.may_publish ||
        provider_gate.error != "MODEL_ASSET_PROVIDER_NOT_CONFIGURED") {
        std::cerr << "validated assets bypassed the provider gate\n";
        return 4;
    }
    const auto configured_gate = ohmymeme::evaluate_model_asset_activation(
        ohmymeme::ModelAssetRegistryStatus::ready,
        ohmymeme::ModelAssetValidationStatus::ready, true);
    if (!configured_gate.may_publish || !configured_gate.error.empty()) {
        std::cerr << "configured providers were not publishable\n";
        return 5;
    }

    const auto no_manifest_plan = ohmymeme::plan_model_index_build(
        ohmymeme::ModelAssetRegistryStatus::not_configured,
        ohmymeme::ModelAssetValidationStatus::missing, false);
    if (!no_manifest_plan.build_legacy || no_manifest_plan.build_multimodal ||
        no_manifest_plan.multimodal_status != "MODEL_ASSET_NOT_CONFIGURED") {
        std::cerr << "missing multimodal assets blocked or polluted legacy build\n";
        return 51;
    }
    const auto no_provider_plan = ohmymeme::plan_model_index_build(
        ohmymeme::ModelAssetRegistryStatus::ready,
        ohmymeme::ModelAssetValidationStatus::ready, false);
    if (!no_provider_plan.build_legacy || no_provider_plan.build_multimodal ||
        no_provider_plan.multimodal_status !=
            "MODEL_ASSET_PROVIDER_NOT_CONFIGURED") {
        std::cerr << "missing providers did not isolate the legacy build\n";
        return 52;
    }
    const auto multimodal_plan = ohmymeme::plan_model_index_build(
        ohmymeme::ModelAssetRegistryStatus::ready,
        ohmymeme::ModelAssetValidationStatus::ready, true);
    if (!multimodal_plan.build_legacy || !multimodal_plan.build_multimodal ||
        !multimodal_plan.multimodal_status.empty()) {
        std::cerr << "ready multimodal providers were not scheduled\n";
        return 53;
    }

    const auto provision_root = root / "provision";
    std::filesystem::create_directories(provision_root);
    const std::string existing_bytes = "already-valid";
    const std::string downloaded_bytes = "downloaded-asset";
    write_text(provision_root / "existing.onnx", existing_bytes);
    ohmymeme::ModelAssetRegistry provision_registry;
    provision_registry.total_declared_size =
        existing_bytes.size() + downloaded_bytes.size();
    provision_registry.models = {
        {"visual", "visual-test", "revision",
         "https://models.invalid/visual", "Apache-2.0", "int8",
         {{"existing.onnx", {}, existing_bytes.size(),
           uppercase(ohmymeme::sha256_bytes(existing_bytes))},
          {"missing.onnx", {}, downloaded_bytes.size(),
           ohmymeme::sha256_bytes(downloaded_bytes)}},
         {"image"}, {"embedding"}, {"cpu"}}};
    int downloads = 0;
    ohmymeme::ModelAssetProvisioner provisioner(
        provision_root, provision_registry,
        [&](const std::string& url, const std::filesystem::path& destination,
            const std::function<bool(std::uint64_t, std::uint64_t)>&
                report_progress) {
            ++downloads;
            if (url != "https://models.invalid/visual/missing.onnx") {
                return false;
            }
            write_text(destination, downloaded_bytes);
            return report_progress(downloaded_bytes.size(),
                                   downloaded_bytes.size());
        });
    if (!provisioner.start() || !provisioner.wait(std::chrono::seconds(5))) {
        std::cerr << "model asset provisioner did not finish\n";
        return 6;
    }
    const auto provisioned = provisioner.progress();
    if (provisioned.status !=
            ohmymeme::ModelAssetProvisionStatus::ready ||
        provisioned.bytes_done != provision_registry.total_declared_size ||
        provisioned.bytes_total != provision_registry.total_declared_size ||
        downloads != 1 ||
        !std::filesystem::is_regular_file(provision_root / "missing.onnx") ||
        std::filesystem::exists(provision_root / "missing.onnx.part")) {
        std::cerr << "model assets were not atomically provisioned\n";
        return 7;
    }

    const auto cancel_root = root / "cancel";
    std::filesystem::create_directories(cancel_root);
    write_text(cancel_root / "keep.onnx", existing_bytes);
    auto cancel_registry = provision_registry;
    cancel_registry.models.front().files = {
        {"keep.onnx", {}, existing_bytes.size(),
         ohmymeme::sha256_bytes(existing_bytes)},
        {"cancel.onnx", {}, downloaded_bytes.size(),
         ohmymeme::sha256_bytes(downloaded_bytes)}};
    ohmymeme::ModelAssetProvisioner cancelled(
        cancel_root, cancel_registry,
        [&](const std::string&, const std::filesystem::path& destination,
            const std::function<bool(std::uint64_t, std::uint64_t)>&
                report_progress) {
            write_text(destination, downloaded_bytes.substr(0, 4));
            while (report_progress(4, downloaded_bytes.size())) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        });
    if (!cancelled.start()) {
        return 8;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    cancelled.cancel();
    if (!cancelled.wait(std::chrono::seconds(5))) {
        return 9;
    }
    const auto cancelled_progress = cancelled.progress();
    if (cancelled_progress.status !=
            ohmymeme::ModelAssetProvisionStatus::cancelled ||
        !std::filesystem::is_regular_file(cancel_root / "keep.onnx") ||
        std::filesystem::exists(cancel_root / "cancel.onnx") ||
        std::filesystem::exists(cancel_root / "cancel.onnx.part")) {
        std::cerr << "cancelled model provision did not roll back safely\n";
        return 10;
    }

    const auto escape_root = root / "escape";
    const auto outside_root = root / "outside";
    std::filesystem::create_directories(escape_root);
    std::filesystem::create_directories(outside_root);
    write_text(outside_root / "preserve.onnx", existing_bytes);
    if (!create_junction(escape_root / "redirect", outside_root)) {
        std::cerr << "could not create junction test fixture\n";
        return 11;
    }
    auto escape_registry = provision_registry;
    escape_registry.total_declared_size = downloaded_bytes.size();
    escape_registry.models.front().files = {
        {"redirect/escaped.onnx", {}, downloaded_bytes.size(),
         ohmymeme::sha256_bytes(downloaded_bytes)}};
    int escape_downloads = 0;
    ohmymeme::ModelAssetProvisioner escaped(
        escape_root, escape_registry,
        [&](const std::string&, const std::filesystem::path& destination,
            const std::function<bool(std::uint64_t, std::uint64_t)>&) {
            ++escape_downloads;
            write_text(destination, downloaded_bytes);
            return true;
        });
    if (!escaped.start() || !escaped.wait(std::chrono::seconds(5))) {
        std::cerr << "junction escape provision did not finish\n";
        return 12;
    }
    const auto escape_progress = escaped.progress();
    if (escape_progress.status !=
            ohmymeme::ModelAssetProvisionStatus::error ||
        escape_progress.error != "MODEL_ASSET_PATH_UNSAFE" ||
        escape_downloads != 0 ||
        std::filesystem::exists(outside_root / "escaped.onnx")) {
        std::cerr << "junction escape was not rejected before download\n";
        return 13;
    }
    escaped.remove_assets();
    if (!std::filesystem::is_regular_file(outside_root / "preserve.onnx")) {
        std::cerr << "model removal traversed an unsafe junction\n";
        return 14;
    }

    auto invalid_text = std::string(R"json({
      "schema_version":1,"pipeline_version":"v2","models":[]
    })json");
    write_text(manifest, invalid_text);
    const auto invalid = ohmymeme::load_model_asset_registry(manifest);
    if (invalid.status != ohmymeme::ModelAssetRegistryStatus::invalid ||
        invalid.error != "MODEL_ASSET_CONTRACT_INCOMPLETE") {
        std::cerr << "incomplete registry was not rejected\n";
        return 15;
    }

    int validation_calls = 0;
    ohmymeme::ModelAssetValidationCache validation_cache(
        [&](const std::filesystem::path& validation_root,
            const ohmymeme::ModelAssetRegistry& validation_registry) {
            ++validation_calls;
            return ohmymeme::validate_model_assets(validation_root,
                                                    validation_registry);
        });
    const auto cached_first = validation_cache.refresh(root, loaded.registry);
    const auto cached_second = validation_cache.snapshot();
    if (validation_calls != 1 || cached_first.status != cached_second.status ||
        cached_first.error != cached_second.error) {
        std::cerr << "model asset validation snapshot repeated full validation\n";
        return 16;
    }
    validation_cache.invalidate();
    static_cast<void>(validation_cache.refresh(root, loaded.registry));
    if (validation_calls != 2) {
        std::cerr << "invalidated model asset validation was not refreshed\n";
        return 17;
    }

    std::filesystem::remove_all(root);
    return 0;
}
