// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/startup_diagnostics.h"

#include "domain/time_types.h"

#include <nuski/core/fs.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

#ifndef TODOBENCH_VERSION
#define TODOBENCH_VERSION "0.0.0"
#endif

namespace todobench {
namespace {

constexpr std::uintmax_t kLogLimitBytes = 1024 * 1024;
constexpr std::size_t kMaxLogLineBytes = 8192;
constexpr std::string_view kDefaultPlatformName = "GUI not initialized";

std::mutex g_mutex;
std::filesystem::path g_logs_dir;
std::string g_last_stage;
std::string g_platform_name{kDefaultPlatformName};

void replace_all(std::string& text, std::string_view needle, std::string_view replacement) {
    if (needle.empty() || needle == "/") return;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        text.replace(pos, needle.size(), replacement);
        pos += replacement.size();
    }
}

std::string redact(std::string value) {
    const auto home_path = nuski::core::StandardPaths::homeDir();
    if (home_path.empty()) return value;
    const auto native_home = home_path.string();
    replace_all(value, native_home, "~");
    const auto generic_home = home_path.generic_string();
    if (generic_home != native_home) {
        replace_all(value, generic_home, "~");
    }
    return value;
}

std::string process_architecture() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__i386__) || defined(_M_IX86)
    return "i386";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64";
#else
    return "unknown";
#endif
}

std::string os_architecture() {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    ::GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: return "x86_64";
        case PROCESSOR_ARCHITECTURE_ARM64: return "arm64";
        case PROCESSOR_ARCHITECTURE_INTEL: return "i386";
        default: return process_architecture();
    }
#else
    struct utsname info {};
    if (::uname(&info) == 0 && info.machine[0] != '\0') {
        return info.machine;
    }
    return process_architecture();
#endif
}

#if defined(__linux__)
std::string read_os_release_pretty_name() {
    std::ifstream input("/etc/os-release");
    std::string line;
    while (std::getline(input, line)) {
        constexpr std::string_view kPrefix = "PRETTY_NAME=";
        if (!line.starts_with(kPrefix)) continue;
        auto value = line.substr(kPrefix.size());
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        if (!value.empty()) return value;
    }
    return {};
}
#endif

std::string os_pretty_name() {
#if defined(_WIN32)
    return "Windows";
#else
#if defined(__linux__)
    if (const auto pretty = read_os_release_pretty_name(); !pretty.empty()) {
        return pretty;
    }
#endif
    struct utsname info {};
    if (::uname(&info) == 0) {
        return std::string(info.sysname) + " " + info.release;
    }
    return "POSIX";
#endif
}

std::filesystem::path resolve_log_directory(const std::filesystem::path& state_directory) {
    if (!state_directory.empty()) return state_directory / "logs";
#if defined(__APPLE__)
    return nuski::core::StandardPaths::homeDir() / "Library" / "Logs" / "TodoBench";
#elif defined(_WIN32)
    if (const char* local = std::getenv("LOCALAPPDATA"); local != nullptr && *local != '\0') {
        return std::filesystem::path(local) / "TodoBench" / "logs";
    }
    return nuski::core::StandardPaths::configDir() / "TodoBench" / "logs";
#else
    if (const char* data_home = std::getenv("XDG_DATA_HOME");
        data_home != nullptr && *data_home != '\0') {
        return std::filesystem::path(data_home) / "TodoBench" / "logs";
    }
    const auto home = nuski::core::StandardPaths::homeDir();
    if (!home.empty()) return home / ".local" / "share" / "TodoBench" / "logs";
    return nuski::core::StandardPaths::cacheDir() / "TodoBench" / "logs";
#endif
}

void rotate_logs(const std::filesystem::path& log_path) {
    auto log1 = log_path;
    log1 += ".1";
    auto log2 = log_path;
    log2 += ".2";
    std::error_code ec;
    std::filesystem::remove(log2, ec);
    ec.clear();
    if (std::filesystem::exists(log1, ec) && !ec) {
        std::filesystem::rename(log1, log2, ec);
    }
    ec.clear();
    if (std::filesystem::exists(log_path, ec) && !ec) {
        std::filesystem::rename(log_path, log1, ec);
    }
}

bool is_utf8_continuation(char ch) noexcept {
    return (static_cast<unsigned char>(ch) & 0xC0u) == 0x80u;
}

void truncate_utf8_bytes(std::string& text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return;
    std::size_t pos = max_bytes;
    while (pos > 0 && is_utf8_continuation(text[pos])) {
        --pos;
    }
    text.resize(pos);
}

void append_log_locked(const std::string& message) {
    if (g_logs_dir.empty()) return;
    const auto log_path = g_logs_dir / "startup.log";
    std::string line = InstantMs::now_utc().format_iso_utc_ms() + " " + redact(message);
    truncate_utf8_bytes(line, kMaxLogLineBytes - 1);
    line.push_back('\n');
    std::error_code ec;
    const bool exists = std::filesystem::exists(log_path, ec) && !ec;
    const std::uintmax_t current_size = exists ? std::filesystem::file_size(log_path, ec) : 0;
    if (!ec && current_size + line.size() > kLogLimitBytes) {
        rotate_logs(log_path);
    }
    std::ofstream output(log_path, std::ios::binary | std::ios::app);
    if (output.is_open()) {
        output.write(line.data(), static_cast<std::streamsize>(line.size()));
        output.flush();
    }
}

}  // namespace

bool initialize_diagnostics(const std::filesystem::path& state_directory) {
    const auto target = resolve_log_directory(state_directory);
    if (target.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(target, ec);
    if (ec || !std::filesystem::is_directory(target, ec) || ec) return false;
    {
        std::ofstream probe(target / "startup.log", std::ios::binary | std::ios::app);
        if (!probe.is_open()) return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_logs_dir = target;
    append_log_locked("startup version=" + std::string(TODOBENCH_VERSION) +
                      " build=" + __DATE__ +
                      " os=" + os_pretty_name() +
                      " os-arch=" + os_architecture() +
                      " process-arch=" + process_architecture());
    return true;
}

void log_startup_stage(const std::string& stage) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_last_stage = stage;
    append_log_locked("stage=" + stage);
}

void set_diagnostics_platform_name(const std::string& platform) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_platform_name = platform.empty() ? std::string(kDefaultPlatformName) : platform;
}

std::string application_log_directory() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_logs_dir.string();
}

std::string application_diagnostics() {
    std::string platform;
    std::string stage;
    std::string log_path;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        platform = g_platform_name;
        stage = g_last_stage;
        log_path = g_logs_dir.string();
    }
    return "TodoBench " + std::string(TODOBENCH_VERSION) + "\n" +
           "Build: " + __DATE__ + "\n" +
           "OS: " + os_pretty_name() + "\n" +
           "OS architecture: " + os_architecture() + "\n" +
           "Process architecture: " + process_architecture() + "\n" +
           "Platform: " + platform + "\n" +
           "Startup stage: " + stage + "\n" +
           "Logs: " + redact(log_path) + "\n";
}

}  // namespace todobench
