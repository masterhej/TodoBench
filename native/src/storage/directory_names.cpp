// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/directory_names.h"
#include "storage/archive_safety.h"
#include "storage/command_transaction.h"
#include <nuski/core/unicode_norm.h>
#include <algorithm>

namespace todobench {
namespace {
// Input has already been validated. Keep the byte offsets to copy the original encoding.
char32_t next_codepoint(std::string_view text, size_t& offset) {
    const auto first = static_cast<unsigned char>(text[offset++]);
    if (first < 0x80) return first;
    char32_t codepoint = first & (first < 0xe0 ? 0x1f : first < 0xf0 ? 0x0f : 0x07);
    while (offset < text.size() && (text[offset] & 0xc0) == 0x80)
        codepoint = (codepoint << 6) | (text[offset++] & 0x3f);
    return codepoint;
}
} // namespace

std::filesystem::path native_io_path(const std::filesystem::path& path) {
#ifdef _WIN32
    std::error_code ec;
    const auto abs = std::filesystem::absolute(path, ec);
    auto wide = (ec ? path : abs.lexically_normal()).native();
    std::replace(wide.begin(), wide.end(), L'/', L'\\');
    if (wide.size() < 240 || wide.starts_with(L"\\\\?\\") || wide.starts_with(L"\\\\.\\")) {
        return path;
    }
    if (wide.starts_with(L"\\\\")) return std::filesystem::path(L"\\\\?\\UNC\\" + wide.substr(2));
    if (wide.size() >= 2 && wide[1] == L':') return std::filesystem::path(L"\\\\?\\" + wide);
#endif
    return path;
}

std::string portable_path_utf8(const std::filesystem::path& path) {
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
}

std::string normalized_path_utf8(const std::filesystem::path& path) {
    const auto bytes = portable_path_utf8(path.lexically_normal());
    return nuski::core::isValidUtf8(bytes) ? nuski::core::normalizeNfc(bytes) : bytes;
}

std::string directory_key(const std::string& value) {
    if (!nuski::core::isValidUtf8(value)) return value;
    return nuski::core::caseFold(nuski::core::normalizeNfc(value));
}

std::string directory_base(const std::string& title, const std::string& kind) {
    const auto text = nuski::core::isValidUtf8(title) ? nuski::core::toLower(nuski::core::normalizeNfc(title)) : "";
    std::string result;
    bool separator = false;
    for (size_t offset = 0; offset < text.size();) {
        const auto start = offset;
        if (!nuski::core::isLetterOrNumber(next_codepoint(text, offset))) {
            separator = !result.empty();
            continue;
        }
        if (separator) result += '-';
        separator = false;
        result.append(text, start, offset - start);
    }
    const auto fallback = !kind.empty() && nuski::core::isValidUtf8(kind) ? kind : "item";
    if (result.empty()) result = fallback;
    if (!validate_archive_entry({result, ArchiveEntryType::Directory}).valid) result = fallback + '-' + result;
    result = nuski::core::truncateUtf8Bytes(result, 80);
    while (result.ends_with('-')) result.pop_back();
    return result;
}

std::string allocate_directory_name(const std::string& title, const std::string& kind, std::set<std::string>& occupied) {
    const auto base = directory_base(title, kind);
    auto candidate = base;
    int suffix = 2;
    while (!occupied.insert(directory_key(candidate)).second) candidate = base + "-" + std::to_string(suffix++);
    return candidate;
}
std::filesystem::path allocate_directory(const std::filesystem::path& parent, const std::string& title,
                                          const std::string& kind, const std::filesystem::path& exclude) {
    std::set<std::string> occupied;
    std::vector<std::filesystem::path> entries;
    if (auto* transaction = CommandTransaction::current()) entries = transaction->children(parent);
    else if (std::filesystem::exists(parent))
        for (const auto& entry : std::filesystem::directory_iterator(parent)) entries.push_back(entry.path());
    for (const auto& entry : entries) if (entry != exclude) occupied.insert(directory_key(portable_path_utf8(entry.filename())));
    return parent / path_from_utf8(allocate_directory_name(title, kind, occupied));
}
} // namespace todobench
