#pragma once

#include "ohmymeme/sync_service.h"

#include <map>
#include <memory>
#include <string>

namespace ohmymeme {

struct AwsSigV4Signature {
    std::string authorization;
    std::string canonical_request;
    std::string string_to_sign;
};

// Signs one deterministic AWS S3 request for transports and fixture tests.
AwsSigV4Signature sign_aws_s3_request(
    const std::string& method, const std::string& canonical_uri,
    const std::string& canonical_query,
    const std::map<std::string, std::string>& headers,
    const std::string& payload_hash, const std::string& region,
    const std::string& access_key, const std::string& secret_key,
    const std::string& amz_date);

// Creates a configured FTP, WebDAV, S3, or R2 transport.
std::shared_ptr<SyncBackend> create_sync_transport(
    const nlohmann::json& settings);

}  // namespace ohmymeme
