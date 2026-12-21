// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/workspace_creation.h"
#include "storage/directory_names.h"
#include <nuski/core/crypto.h>
#include <stdexcept>

namespace todobench {
namespace {
class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::filesystem::path& parent)
        : path_(parent / (".todobench-new-" + nuski::core::uuidV4().substr(0, 12))) {
        if (!std::filesystem::create_directory(native_io_path(path_)))
            throw std::runtime_error("workspace staging directory already exists");
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
    ~ScopedTempDir() {
        std::error_code ignored;
        if (!path_.empty()) std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }
    void release() { path_.clear(); }

private:
    std::filesystem::path path_;
};

std::filesystem::path workspace_destination(const std::filesystem::path& root) {
    auto destination = std::filesystem::absolute(root);
    // A trailing separator or "/." makes parent_path() point inside the chosen
    // folder. Remove those components so staging remains beside the workspace.
    while (destination != destination.root_path()
           && (destination.filename().empty() || destination.filename() == ".")) {
        destination = destination.parent_path();
    }
    return destination;
}

void ensure_empty_destination(const std::filesystem::path& root) {
    if (std::filesystem::is_symlink(root)) throw std::runtime_error("workspace path must not be a symbolic link");
    if (!std::filesystem::exists(root)) return;
    if (!std::filesystem::is_directory(root) || !std::filesystem::is_empty(root)) {
        throw std::runtime_error("workspace directory must be empty");
    }
}

void publish(const std::filesystem::path& staging, const std::filesystem::path& root) {
    ensure_empty_destination(root);
    // remove() only removes an empty directory; files appearing during creation cause failure.
    const auto removed_empty = std::filesystem::remove(root);
    std::error_code error;
    std::filesystem::rename(staging, root, error);
    if (!error) return;
    if (removed_empty) {
        std::error_code restore_error;
        std::filesystem::create_directory(root, restore_error);
    }
    throw std::runtime_error(error.message());
}

}  // namespace

SaveResult create_staged_workspace(const std::filesystem::path& root,
    const std::function<void(const std::filesystem::path&)>& populate) {
    try {
        const auto destination = workspace_destination(root);
        ensure_empty_destination(destination);
        std::filesystem::create_directories(destination.parent_path());
        ScopedTempDir staging(destination.parent_path());
        populate(staging.path());
        publish(staging.path(), destination);
        staging.release();
        return {SaveStatus::Saved, root.string(), {}};
    } catch (const std::exception& error) {
        return {SaveStatus::Error, root.string(), error.what()};
    }
}

}  // namespace todobench
