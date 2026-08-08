#include "ohmymeme/diagnostic_log.h"

#include <windows.h>

#include <deque>
#include <iomanip>
#include <mutex>
#include <regex>
#include <sstream>

namespace ohmymeme {
namespace {

constexpr std::size_t kMaximumLines = 5000;
std::mutex log_mutex;
std::deque<std::string> log_lines;

std::string timestamp() {
    SYSTEMTIME value{};
    GetSystemTime(&value);
    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << value.wYear << '-'
           << std::setw(2) << value.wMonth << '-' << std::setw(2) << value.wDay
           << 'T' << std::setw(2) << value.wHour << ':' << std::setw(2)
           << value.wMinute << ':' << std::setw(2) << value.wSecond << '.'
           << std::setw(3) << value.wMilliseconds << 'Z';
    return output.str();
}

}  // namespace

std::string sanitize_diagnostic_text(std::string text) {
    static const std::regex secret_assignment(
        R"((ftp_password|s3_access_key|s3_secret_key|r2_access_key_id|r2_secret_access_key|webdav_password)\s*[:=]\s*[^\s,}\]]+)",
        std::regex::icase);
    static const std::regex dpapi_value(R"(dpapi:[A-Za-z0-9+/=]+)",
                                        std::regex::icase);
    static const std::regex signed_query(
        R"((X-Amz-(Signature|Credential|Security-Token)=)[^&\s]+)",
        std::regex::icase);
    static const std::regex authorization(R"(Authorization:\s*[^\r\n]+)",
                                          std::regex::icase);
    text = std::regex_replace(text, secret_assignment, "$1=[redacted]");
    text = std::regex_replace(text, dpapi_value, "dpapi:[redacted]");
    text = std::regex_replace(text, signed_query, "$1[redacted]");
    return std::regex_replace(text, authorization,
                              "Authorization: [redacted]");
}

void write_diagnostic_log(std::string_view component, std::string_view message,
                          std::string_view level) {
    auto line = timestamp() + " [" + std::string(level) + "] [" +
                std::string(component) + "] " + std::string(message);
    line = sanitize_diagnostic_text(std::move(line));
    OutputDebugStringA((line + "\n").c_str());
    std::scoped_lock lock(log_mutex);
    log_lines.push_back(std::move(line));
    while (log_lines.size() > kMaximumLines) {
        log_lines.pop_front();
    }
}

std::vector<std::string> diagnostic_log_lines() {
    std::scoped_lock lock(log_mutex);
    return {log_lines.begin(), log_lines.end()};
}

void clear_diagnostic_log() {
    std::scoped_lock lock(log_mutex);
    log_lines.clear();
}

}  // namespace ohmymeme
