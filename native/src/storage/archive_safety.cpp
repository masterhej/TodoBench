// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/archive_safety.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <nuski/core/unicode_norm.h>

namespace todobench {
namespace {

bool is_absolute(const std::string& path) {
    return path.starts_with('/') || path.starts_with('\\') || (path.size() > 1 && path[1] == ':');
}

bool valid_component(const std::string& part) {
    if (part.back() == '.' || part.back() == ' ') return false;
    for (const unsigned char ch : part) {
        if (ch < 32 || ch == 127 || std::string_view(":<>\"|?*").find(ch) != std::string_view::npos) return false;
    }
    static const std::set<std::string> reserved{
        "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    return !reserved.contains(nuski::core::caseFold(part.substr(0, part.find('.'))));
}

std::string normalize(const std::string& path) {
    std::vector<std::string> parts;
    std::string portable = path;
    std::replace(portable.begin(), portable.end(), '\\', '/');
    std::stringstream stream(portable);
    std::string part;
    while (std::getline(stream, part, '/')) {
        if (part.empty() || part == ".") continue;
        if (!valid_component(part)) return {};
        parts.push_back(part);
    }
    std::string result;
    for (const auto& value : parts) {
        if (!result.empty()) result += '/';
        result += value;
    }
    return result;
}

bool unsafe_type(ArchiveEntryType type) {
    return type == ArchiveEntryType::SymbolicLink || type == ArchiveEntryType::HardLink
        || type == ArchiveEntryType::Device || type == ArchiveEntryType::Other;
}

}  // namespace

ArchiveValidationResult validate_archive_entry(const ArchiveEntryInfo& entry) {
    if (!nuski::core::isValidUtf8(entry.path)) return {false, {}, "archive path is not UTF-8"};
    if (entry.path.empty()) return {false, {}, "archive entry has an empty path"};
    if (is_absolute(entry.path)) return {false, {}, "archive entry path is absolute: " + entry.path};
    if (unsafe_type(entry.type)) return {false, {}, "archive entry type is not permitted: " + entry.path};
    std::string portable = entry.path;
    std::replace(portable.begin(), portable.end(), '\\', '/');
    if ((portable == "." || portable == "./") && entry.type == ArchiveEntryType::Directory) {
        return {true, ".", {}};
    }
    const auto normalized_path = normalize(entry.path);
    if (normalized_path.empty()) return {false, {}, "archive entry escapes its root: " + entry.path};
    return {true, normalized_path, {}};
}

bool ArchivePathRegistry::add(const ArchiveEntryInfo& entry, std::string& error) {
    const auto normalized = validate_archive_entry(entry);
    if (!normalized.valid) { error = normalized.error; return false; }
    std::stringstream parts(normalized.normalized_path);
    std::string part, prefix;
    while (std::getline(parts, part, '/')) {
        if (!prefix.empty()) prefix += '/';
        prefix += part;
        const auto key = nuski::core::caseFold(nuski::core::normalizeNfc(prefix));
        const auto directory = prefix != normalized.normalized_path || entry.type == ArchiveEntryType::Directory;
        const auto existing = components_.find(key);
        if (existing != components_.end() && existing->second != std::pair{prefix, directory}) {
            error = "archive contains conflicting paths: " + prefix; return false;
        }
        components_[key] = {prefix, directory};
    }
    if (!explicit_paths_.insert(normalized.normalized_path).second) {
        error = "archive contains duplicate normalized path: " + normalized.normalized_path; return false;
    }
    return true;
}

std::vector<std::string> validate_archive_manifest(const std::vector<ArchiveEntryInfo>& entries,
                                                   std::string& error) {
    ArchivePathRegistry registry;
    std::vector<std::string> normalized;
    for (const auto& entry : entries) {
        if (!registry.add(entry, error)) return {};
        normalized.push_back(validate_archive_entry(entry).normalized_path);
    }
    return normalized;
}

}  // namespace todobench
