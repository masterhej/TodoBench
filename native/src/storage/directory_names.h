// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace todobench {
inline std::filesystem::path path_from_utf8(std::string_view bytes) {
    return std::filesystem::path(std::u8string(bytes.begin(), bytes.end()));
}
std::filesystem::path native_io_path(const std::filesystem::path& path);
std::string portable_path_utf8(const std::filesystem::path& path);
std::string normalized_path_utf8(const std::filesystem::path& path);
std::string directory_key(const std::string& value);
std::string directory_base(const std::string& title, const std::string& kind);
std::string allocate_directory_name(const std::string& title, const std::string& kind, std::set<std::string>& occupied);
std::filesystem::path allocate_directory(const std::filesystem::path& parent, const std::string& title,
                                          const std::string& kind, const std::filesystem::path& exclude = {});
} // namespace todobench
