// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/machine_state.h"

#include "storage/ini_settings.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>

namespace todobench {
namespace {

constexpr std::size_t kRecentLimit = 8;

std::mutex& state_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::filesystem::path& configured_state_directory() {
    static std::filesystem::path directory;
    return directory;
}

IniSettingsStore machine_settings_locked(IniSettingsStore::Mode mode) {
    const auto& state_directory = configured_state_directory();
    if (!state_directory.empty()) {
        return IniSettingsStore::for_state_directory(state_directory, mode);
    }
    return IniSettingsStore::for_user(mode);
}

}  // namespace

void set_machine_state_directory(const std::filesystem::path& state_directory) {
    std::lock_guard<std::mutex> lock(state_mutex());
    configured_state_directory() = state_directory;
}

void remember_workspace(const std::filesystem::path& root) {
    if (root.empty()) return;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(root, error);
    if (error) return;
    const std::string path = absolute.lexically_normal().string();
    std::lock_guard<std::mutex> lock(state_mutex());
    auto settings = machine_settings_locked(IniSettingsStore::Mode::read_write);
    auto values = settings.string_list_value_or("recentWorkspaces");
    values.erase(std::remove(values.begin(), values.end(), path), values.end());
    values.insert(values.begin(), path);
    if (values.size() > kRecentLimit) values.resize(kRecentLimit);
    settings.set_string_list_value("recentWorkspaces", std::move(values));
    settings.set_string_value("lastWorkspace", path);
    settings.sync();
}

std::filesystem::path last_workspace() {
    std::lock_guard<std::mutex> lock(state_mutex());
    const auto settings = machine_settings_locked(IniSettingsStore::Mode::read_only);
    const auto last = settings.string_value_or("lastWorkspace");
    if (!last.empty()) return std::filesystem::path(last);
    const auto recent = settings.string_list_value_or("recentWorkspaces");
    return recent.empty() ? std::filesystem::path{} : std::filesystem::path(recent.front());
}

std::vector<std::filesystem::path> recent_workspaces() {
    std::vector<std::filesystem::path> paths;
    std::lock_guard<std::mutex> lock(state_mutex());
    const auto settings = machine_settings_locked(IniSettingsStore::Mode::read_only);
    for (const auto& value : settings.string_list_value_or("recentWorkspaces")) {
        if (!value.empty()) paths.emplace_back(value);
    }
    return paths;
}

bool hide_to_tray_enabled() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return machine_settings_locked(IniSettingsStore::Mode::read_only)
        .bool_value("hideToTray", true);
}

void set_hide_to_tray_enabled(bool enabled) {
    std::lock_guard<std::mutex> lock(state_mutex());
    auto settings = machine_settings_locked(IniSettingsStore::Mode::read_write);
    settings.set_bool_value("hideToTray", enabled);
    settings.sync();
}

}  // namespace todobench
