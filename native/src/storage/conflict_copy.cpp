// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/conflict_copy.h"
#include <nuski/core/fs.h>
#include <nuski/core/crypto.h>
namespace todobench {
bool retain_conflict(const std::filesystem::path& root, const std::string& name,
                     const std::string& disk, const std::string& local, std::string& error) {
    const auto directory = root / ".todobench" / "conflicts";
    std::error_code fs_error;
    std::filesystem::create_directories(directory, fs_error);
    if (fs_error) { error = fs_error.message(); return false; }
    const auto prefix = name + "--" + nuski::core::uuidV4();
    if (!nuski::core::AtomicFile::write(directory / (prefix + "--disk"), disk, &error, true) ||
        !nuski::core::AtomicFile::write(directory / (prefix + "--local"), local, &error, true)) return false;
    error = "file changed on disk; both versions retained in .todobench/conflicts/";
    return true;
}
}
