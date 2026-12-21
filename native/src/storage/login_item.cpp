// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/login_item.h"

#include <nuski/core/fs.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

namespace todobench {
namespace {
#ifdef _WIN32
constexpr auto run_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

struct RegistryKey {
    HKEY handle{};
    ~RegistryKey() { if (handle) RegCloseKey(handle); }
};

LSTATUS update_registry(bool enabled) {
    RegistryKey key;
    auto status = RegOpenKeyExW(HKEY_CURRENT_USER, run_key, 0, KEY_SET_VALUE, &key.handle);
    if (status == ERROR_FILE_NOT_FOUND && enabled)
        status = RegCreateKeyExW(HKEY_CURRENT_USER, run_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key.handle, nullptr);
    if (status != ERROR_SUCCESS) return status;
    if (!enabled) return RegDeleteValueW(key.handle, L"TodoBench");

    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) {
        const auto error = GetLastError();
        return error ? static_cast<LSTATUS>(error) : ERROR_INSUFFICIENT_BUFFER;
    }
    executable.resize(length);
    const auto command = L"\"" + executable + L"\"";
    return RegSetValueExW(key.handle, L"TodoBench", 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                          static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
}
#else
namespace fs = std::filesystem;

#ifdef __APPLE__
fs::path autostart_path() {
    return nuski::core::StandardPaths::homeDir() / "Library/LaunchAgents/com.todobench.app.plist";
}

std::string executable_path() {
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (!size || _NSGetExecutablePath(path.data(), &size) != 0) return {};
    const auto end = path.find('\0');
    if (end != std::string::npos) path.resize(end);
    return path;
}

std::string login_contents(const std::string& executable) {
    std::string escaped;
    for (const auto ch : executable) {
        if (ch == '&') escaped += "&amp;";
        else if (ch == '<') escaped += "&lt;";
        else if (ch == '>') escaped += "&gt;";
        else escaped += ch;
    }
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\"><dict>"
           "<key>Label</key><string>com.todobench.app</string>"
           "<key>ProgramArguments</key><array><string>" + escaped + "</string></array>"
           "<key>RunAtLoad</key><true/>"
           "</dict></plist>\n";
}
#else
fs::path autostart_path() {
    const auto* xdg = std::getenv("XDG_CONFIG_HOME");
    const auto config = xdg && fs::path(xdg).is_absolute()
        ? fs::path(xdg) : nuski::core::StandardPaths::homeDir() / ".config";
    return config / "autostart/todobench.desktop";
}

std::string executable_path() {
#ifdef __FreeBSD__
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    size_t size = 0;
    if (sysctl(mib, 4, nullptr, &size, nullptr, 0) != 0 || !size) return {};
    std::string path(size, '\0');
    if (sysctl(mib, 4, path.data(), &size, nullptr, 0) != 0) return {};
    return path.c_str();
#else
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error).string();
#endif
}

std::string login_contents(const std::string& executable) {
    std::string escaped;
    for (const auto ch : executable) {
        // The desktop entry reader unescapes backslashes before parsing Exec.
        if (ch == '\\') escaped += "\\\\\\\\";
        else if (ch == '%') escaped += "%%";
        else {
            if (ch == '"' || ch == '$' || ch == '`') escaped += "\\\\";
            escaped += ch;
        }
    }
    return "[Desktop Entry]\nType=Application\nName=TodoBench\nExec=\"" + escaped +
           "\"\nIcon=todobench\nTerminal=false\nX-GNOME-Autostart-enabled=true\n";
}
#endif
#endif
}  // namespace

bool login_item_enabled() {
#ifdef _WIN32
    RegistryKey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, run_key, 0, KEY_QUERY_VALUE, &key.handle) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = 0;
    return RegQueryValueExW(key.handle, L"TodoBench", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
           (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
#else
    std::error_code error;
    return fs::exists(autostart_path(), error);
#endif
}

bool set_login_item_enabled(bool enabled, std::string& error) {
#ifdef _WIN32
    const auto status = update_registry(enabled);
    if (status == ERROR_SUCCESS || (!enabled && status == ERROR_FILE_NOT_FOUND)) return true;
    error = std::system_category().message(status);
    return false;
#else
    const auto path = autostart_path();
    std::error_code fs_error;
    if (!enabled) {
        fs::remove(path, fs_error);
        if (fs_error) error = fs_error.message();
        return !fs_error;
    }
    const auto executable = executable_path();
    if (executable.empty() || executable.find_first_of("\r\n") != std::string::npos) {
        error = "Unable to determine a usable executable path";
        return false;
    }
    fs::create_directories(path.parent_path(), fs_error);
    if (fs_error) { error = fs_error.message(); return false; }
    return nuski::core::AtomicFile::write(path, login_contents(executable), &error, true);
#endif
}

}  // namespace todobench
