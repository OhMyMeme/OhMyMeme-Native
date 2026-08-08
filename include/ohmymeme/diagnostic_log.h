#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ohmymeme {

// Removes credentials and signed request data from diagnostic text.
std::string sanitize_diagnostic_text(std::string text);

// Appends one bounded, timestamped diagnostic event.
void write_diagnostic_log(std::string_view component, std::string_view message,
                          std::string_view level = "info");

// Returns a stable copy of current diagnostic events.
std::vector<std::string> diagnostic_log_lines();

// Clears process diagnostics for isolated tests.
void clear_diagnostic_log();

}  // namespace ohmymeme
