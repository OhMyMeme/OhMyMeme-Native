#include "ohmymeme/runtime_paths.h"

#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <cwctype>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ohmymeme {
namespace {

std::string utf8_from_wide(const std::wstring& value) {
#ifdef _WIN32
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
        nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
#else
    return std::string(value.begin(), value.end());
#endif
}

std::wstring wide_from_utf8(const std::string& value) {
#ifdef _WIN32
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                            static_cast<int>(value.size()), result.data(), size) <=
        0) {
        return {};
    }
    return result;
#else
    return std::wstring(value.begin(), value.end());
#endif
}

std::wstring trim(std::wstring value) {
    while (!value.empty() && (value.front() == L' ' || value.front() == L'\t' ||
                              value.front() == L'\r' || value.front() == L'\n')) {
        value.erase(value.begin());
    }
    while (!value.empty() && (value.back() == L' ' || value.back() == L'\t' ||
                              value.back() == L'\r' || value.back() == L'\n')) {
        value.pop_back();
    }
    return value;
}

std::wstring comparable_path(const std::filesystem::path& path) {
    std::error_code error;
    auto normalized = std::filesystem::weakly_canonical(path, error);
    if (error) normalized = path.lexically_normal();
    auto value = normalized.wstring();
#ifdef _WIN32
    std::replace(value.begin(), value.end(), L'/', L'\\');
    std::transform(value.begin(), value.end(), value.begin(), towlower);
#endif
    while (value.size() > 1 &&
           (value.back() == L'/' || value.back() == L'\\')) {
        value.pop_back();
    }
    return value;
}

bool same_or_below(const std::wstring& candidate, const std::wstring& parent) {
    if (candidate == parent) return true;
    if (candidate.size() <= parent.size() ||
        candidate.compare(0, parent.size(), parent) != 0) {
        return false;
    }
    const auto separator = candidate[parent.size()];
    return separator == L'/' || separator == L'\\';
}

}  // namespace

std::filesystem::path resolve_data_root(
    const std::filesystem::path& bootstrap_file,
    const std::filesystem::path& default_root) {
    std::ifstream input(bootstrap_file, std::ios::binary);
    if (!input) {
        return default_root;
    }
    std::string encoded;
    std::getline(input, encoded);
    std::wstring value = wide_from_utf8(encoded);
    value = trim(std::move(value));
    if (value.empty()) {
        return default_root;
    }
    const std::filesystem::path candidate(value);
    if (!candidate.is_absolute()) {
        return default_root;
    }
    return candidate;
}

bool write_data_root(const std::filesystem::path& bootstrap_file,
                     const std::filesystem::path& data_root) {
    if (!data_root.is_absolute()) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(bootstrap_file.parent_path(), error);
    if (error) {
        return false;
    }
    const auto temporary = bootstrap_file.wstring() + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            return false;
        }
        const auto encoded = utf8_from_wide(data_root.wstring());
        output.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
        output.put('\n');
        if (!output) {
            return false;
        }
    }
    std::filesystem::remove(bootstrap_file, error);
    error.clear();
    std::filesystem::rename(temporary, bootstrap_file, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

bool data_root_is_allowed(const std::filesystem::path& data_root,
                          const std::filesystem::path& install_directory,
                          const std::filesystem::path& windows_directory) {
    if (!data_root.is_absolute() || !install_directory.is_absolute() ||
        !windows_directory.is_absolute()) {
        return false;
    }
    const auto candidate = comparable_path(data_root);
    return !candidate.empty() &&
           !same_or_below(candidate, comparable_path(install_directory)) &&
           !same_or_below(candidate, comparable_path(windows_directory));
}

bool ensure_data_root_writable(const std::filesystem::path& data_root) {
    if (!data_root.is_absolute()) return false;
    std::error_code error;
    std::filesystem::create_directories(data_root, error);
    if (error || !std::filesystem::is_directory(data_root, error) || error) {
        return false;
    }
#ifdef _WIN32
    const auto probe = data_root / (L".ohmymeme-write-probe-" +
                                    std::to_wstring(GetCurrentProcessId()) + L"-" +
                                    std::to_wstring(GetTickCount64()) + L".tmp");
    const HANDLE file = CreateFileW(
        probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    constexpr char value[] = "probe";
    DWORD written = 0;
    const bool ok = WriteFile(file, value, sizeof(value) - 1, &written, nullptr) &&
                    written == sizeof(value) - 1 && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
#else
    const auto probe = data_root / ".ohmymeme-write-probe.tmp";
    std::ofstream output(probe, std::ios::binary | std::ios::trunc);
    output << "probe";
    const bool ok = static_cast<bool>(output);
    output.close();
    std::filesystem::remove(probe, error);
    return ok;
#endif
}

std::wstring singleton_mutex_name(
    const std::filesystem::path& executable_path) {
    const auto identity = comparable_path(executable_path);
    uint64_t hash = 14695981039346656037ull;
    for (const auto value : identity) {
        hash ^= static_cast<uint64_t>(value);
        hash *= 1099511628211ull;
    }
    std::wostringstream name;
    name << L"Local\\OhMyMemeNativeSingleton-" << std::hex << std::setw(16)
         << std::setfill(L'0') << hash;
    return name.str();
}

}  // namespace ohmymeme
