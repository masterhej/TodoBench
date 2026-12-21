// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/command_transaction.h"
#include "storage/directory_names.h"
#include "storage/workspace_store.h"

#include <nuski/core/crypto.h>
#include <nuski/core/fs.h>
#include <nuski/core/json.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <fcntl.h>
#elif defined(__APPLE__)
#include <stdio.h>
#endif
#endif

namespace todobench {
namespace {
namespace fs = std::filesystem;
thread_local CommandTransaction* active = nullptr;
std::function<void(const FileOperation&, bool)> fault_hook;
constexpr size_t max_command_bytes = 64 * 1024 * 1024;

fs::path path_key(const fs::path& path) {
    return path_from_utf8(normalized_path_utf8(path));
}
fs::path relative_key(const fs::path& path, const fs::path& parent) { return path_key(path).lexically_relative(path_key(parent)); }
bool below(const fs::path& path, const fs::path& parent) {
    const auto relative = relative_key(path, parent);
    return !relative.empty() && *relative.begin() != "..";
}
bool same_tree(const FileTree& left, const FileTree& right) {
    std::multimap<fs::path, std::string> a, b;
    for (const auto& [path, value] : left) a.emplace(path_key(path), value);
    for (const auto& [path, value] : right) b.emplace(path_key(path), value);
    return a == b;
}
fs::path relative_spelling(const fs::path& path, const fs::path& prefix) {
    if (path_key(path) == path_key(prefix)) return ".";
    if (prefix == ".") return path;
    // The caller has already checked the normalized prefix. Keep the original
    // spelling of the remaining components (Linux can contain decomposed names).
    auto iterator = path.begin();
    for (auto part = prefix.begin(); part != prefix.end() && iterator != path.end(); ++part) ++iterator;
    fs::path result;
    for (; iterator != path.end(); ++iterator) result /= *iterator;
    return result;
}

std::string read_bytes(const fs::path& path) {
    std::ifstream input(native_io_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path.string());
    std::string bytes;
    std::array<char, 64 * 1024> buffer;
    while (input) {
        input.read(buffer.data(), buffer.size());
        bytes.append(buffer.data(), static_cast<size_t>(input.gcount()));
    }
    if (input.bad() || !input.eof()) throw std::runtime_error("Cannot read " + path.string());
    return bytes;
}

std::string fingerprint(const fs::directory_entry& entry) {
    if (entry.is_symlink()) throw std::runtime_error("Symbolic link requires manual review: " + entry.path().string());
    if (entry.is_directory()) return "directory";
    if (!entry.is_regular_file()) throw std::runtime_error("Unsupported file: " + entry.path().string());
    std::ifstream input(native_io_path(entry.path()), std::ios::binary);
    nuski::core::Sha256 hash;
    std::array<char, 64 * 1024> buffer;
    while (input) {
        input.read(buffer.data(), buffer.size());
        hash.update(std::string_view(buffer.data(), static_cast<size_t>(input.gcount())));
    }
    if (!input.eof() || input.bad()) throw std::runtime_error("Cannot hash " + entry.path().string());
    return hash.finalHex();
}

FileTree disk_tree(const fs::path& path) {
    const auto io = native_io_path(path);
    if (!fs::exists(fs::symlink_status(io))) return {};
    FileTree result{{".", fingerprint(fs::directory_entry(io))}};
    if (result.at(".") != "directory") return result;
    for (const auto& entry : fs::recursive_directory_iterator(io))
        result[entry.path().lexically_relative(io)] = fingerprint(entry);
    return result;
}

FileTree disk_node(const fs::path& path) {
    const auto status = fs::symlink_status(native_io_path(path));
    if (!fs::exists(status)) return {};
    if (fs::is_symlink(status)) return {{".", "symlink"}};
    return {{".", fs::is_directory(status) ? "directory" : "file"}};
}
FileTree disk_children(const fs::path& path) {
    auto result = disk_node(path);
    if (result.empty() || result.at(".") != "directory") return result;
    for (const auto& entry : fs::directory_iterator(native_io_path(path))) result[entry.path().filename()] = disk_node(entry.path()).at(".");
    return result;
}

void replace_tree(FileTree& tree, const fs::path& root, const fs::path& path, const FileTree& replacement) {
    if (below(root, path)) {
        tree.clear();
        const auto prefix = relative_key(root, path);
        for (const auto& [key, value] : replacement)
            if (below(key, prefix)) tree[relative_spelling(key, prefix)] = value;
    } else if (below(path, root)) {
        const auto prefix = relative_key(path, root);
        std::erase_if(tree, [&](const auto& entry) { return below(entry.first, prefix); });
        for (const auto& [key, value] : replacement) tree[key == "." ? prefix : (prefix / key).lexically_normal()] = value;
    }
}

void overlay(FileTree& tree, const fs::path& root, const FileOperation& operation) {
    if (operation.kind == FileOperation::Kind::Move) {
        replace_tree(tree, root, operation.path, {});
        replace_tree(tree, root, operation.destination, operation.after);
    } else replace_tree(tree, root, operation.path, operation.after);
}

FileOperation inverse(FileOperation op) {
    if (op.kind == FileOperation::Kind::Move) std::swap(op.path, op.destination);
    std::swap(op.before, op.after);
    std::swap(op.before_bytes, op.after_bytes);
    return op;
}

void conflict(const fs::path& path) {
    throw std::runtime_error("Filesystem conflict at " + path.string()
        + ". The file or folder changed outside TodoBench. Preserve those changes and restore the expected file before retrying; history has not advanced.");
}

void atomic_write(const fs::path& path, const std::string& bytes) {
    std::string error;
    if (!nuski::core::AtomicFile::write(path, bytes, &error, false))
        throw std::runtime_error("Cannot write " + path.string() + ": " + error);
}

void exclusive_move(const fs::path& source, const fs::path& destination) {
#ifdef __linux__
    if (::syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), 1) != 0)
        throw fs::filesystem_error("Cannot reserve move destination", source, destination, std::error_code(errno, std::generic_category()));
#elif defined(__APPLE__)
    if (::renamex_np(source.c_str(), destination.c_str(), RENAME_EXCL) != 0)
        throw fs::filesystem_error("Cannot reserve move destination", source, destination, std::error_code(errno, std::generic_category()));
#elif defined(_WIN32)
    if (!MoveFileExW(native_io_path(source).c_str(), native_io_path(destination).c_str(), MOVEFILE_WRITE_THROUGH))
        throw fs::filesystem_error("Cannot reserve move destination", source, destination,
                                   std::error_code(static_cast<int>(GetLastError()), std::system_category()));
#else
    if (fs::exists(fs::symlink_status(destination))) conflict(destination);
    fs::rename(source, destination);
#endif
}

using nuski::core::NativeFileHandle;

NativeFileHandle open_temporary(const fs::path& parent, fs::path& staged) {
#ifdef _WIN32
    staged = parent / (".todobench-write-" + nuski::core::uuidV4().substr(0, 12));
    auto handle = CreateFileW(native_io_path(staged).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw fs::filesystem_error("Cannot create temporary file", staged,
                                   std::error_code(static_cast<int>(GetLastError()), std::system_category()));
#else
    auto name = (parent / ".todobench-write-XXXXXX").string();
    const auto handle = ::mkstemp(name.data());
    if (handle == -1) throw std::system_error(errno, std::generic_category(), "Cannot create temporary file");
    staged = name;
#endif
    return handle;
}

void write_temporary(NativeFileHandle handle, std::string_view bytes) {
    while (!bytes.empty()) {
#ifdef _WIN32
        DWORD written = 0;
        const auto chunk = std::min<size_t>(bytes.size(), 1024 * 1024);
        if (!WriteFile(handle, bytes.data(), static_cast<DWORD>(chunk), &written, nullptr))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Cannot write temporary file");
#else
        const auto written = ::write(handle, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR) continue;
        if (written < 0) throw std::system_error(errno, std::generic_category(), "Cannot write temporary file");
#endif
        if (!written) throw std::runtime_error("Short write to temporary file");
        bytes.remove_prefix(static_cast<size_t>(written));
    }
    std::string error;
    if (!nuski::core::syncFileDurable(handle, &error)) throw std::runtime_error("Cannot sync temporary file: " + error);
}

bool close_temporary(NativeFileHandle handle) {
#ifdef _WIN32
    return CloseHandle(handle) != 0;
#else
    return ::close(handle) == 0;
#endif
}

void create_file_exclusively(const fs::path& path, const std::string& bytes) {
    fs::path staged;
    const auto handle = open_temporary(path.parent_path(), staged);
    bool open = true;
    try {
        write_temporary(handle, bytes);
        // Close before renaming on Windows. Never retry a failed close on POSIX.
        open = false;
        if (!close_temporary(handle)) throw std::runtime_error("Cannot close " + staged.string());
        exclusive_move(staged, path);
    } catch (...) {
        if (open) close_temporary(handle);
        std::error_code ignored;
        fs::remove(native_io_path(staged), ignored);
        throw;
    }
}

void apply(const FileOperation& op, bool rollback) {
    if (!same_tree(disk_tree(op.path), op.before)) conflict(op.path);
    if (op.kind == FileOperation::Kind::Move && !disk_tree(op.destination).empty()) conflict(op.destination);
    if (fault_hook) fault_hook(op, rollback);
    if (!same_tree(disk_tree(op.path), op.before)) conflict(op.path);
    if (op.kind == FileOperation::Kind::Move) exclusive_move(op.path, op.destination);
    else if (op.after.empty()) {
        if (!fs::remove(native_io_path(op.path))) throw std::runtime_error("Cannot remove " + op.path.string());
    } else if (op.kind == FileOperation::Kind::Directory) {
        if (!fs::create_directory(native_io_path(op.path))) conflict(op.path);
    } else if (op.before.empty()) create_file_exclusively(op.path, op.after_bytes);
    else atomic_write(op.path, op.after_bytes);
}

using nuski::core::JsonValue;

JsonValue::Object json_tree(const FileTree& tree) {
    JsonValue::Object result;
    for (const auto& [path, hash] : tree) result[portable_path_utf8(path)] = hash;
    return result;
}

std::string encode_bytes(const std::string& bytes) {
    return nuski::core::base64Encode({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
}

fs::path write_evidence(const fs::path& root, const std::vector<FileOperation>& operations) {
    const auto directory = root / ".todobench" / "recovery";
    fs::create_directories(directory);
    const auto id = nuski::core::uuidV4();
    const auto path = directory / (id + ".json");
    JsonValue::Array steps;
    for (const auto& op : operations) {
        JsonValue::Object step{
            {"kind", static_cast<int>(op.kind)},
            {"path", portable_path_utf8(op.path.lexically_relative(root))},
            {"destination", portable_path_utf8(op.destination.lexically_relative(root))},
            {"before", json_tree(op.before)}, {"after", json_tree(op.after)}};
        step["before_bytes"] = encode_bytes(op.before_bytes);
        step["after_bytes"] = encode_bytes(op.after_bytes);
        steps.emplace_back(std::move(step));
    }
    JsonValue::Object record{{"id", id}, {"operation", "command"}, {"phase", "started"}, {"schema_version", 1}};
    record["steps"] = std::move(steps);
    atomic_write(path, JsonValue(std::move(record)).serialize(4) + '\n');
    return path;
}

void complete_evidence(const fs::path& path) {
    auto record = JsonValue::parse(read_bytes(path));
    auto* object = record ? record->getIf<JsonValue::Object>() : nullptr;
    if (!object) throw std::runtime_error("Invalid recovery evidence: " + path.string());
    (*object)["phase"] = "completed";
    atomic_write(path, record->serialize(4) + '\n');
}
} // namespace

CommandTransaction::CommandTransaction(fs::path root) : root_(fs::absolute(std::move(root)).lexically_normal()), previous_(active) {
    std::error_code error;
    fs::create_directories(root_ / ".todobench" / "recovery", error);
    active = this;
}
CommandTransaction::~CommandTransaction() { active = previous_; }
CommandTransaction* CommandTransaction::current() { return active; }
void CommandTransaction::set_fault_hook(std::function<void(const FileOperation&, bool)> hook) { fault_hook = std::move(hook); }

void CommandTransaction::validate_path(const fs::path& path) const {
    if (!path.is_absolute() || !below(path.lexically_normal(), root_) || path_key(path) == path_key(root_))
        throw std::runtime_error("Command path is outside the workspace: " + path.string());
    auto parent = path.parent_path();
    while (path_key(parent) != path_key(root_) && below(parent, root_)) {
        if (fs::is_symlink(fs::symlink_status(native_io_path(parent)))) throw std::runtime_error("Symbolic link in command path: " + parent.string());
        parent = parent.parent_path();
    }
}

FileTree CommandTransaction::tree(const fs::path& path) {
    validate_path(path);
    if (!expected_.contains(path)) expected_[path] = disk_tree(path);
    auto result = expected_.at(path);
    for (const auto& op : operations_) overlay(result, path, op);
    return result;
}
FileTree CommandTransaction::node(const fs::path& path) {
    validate_path(path);
    if (!expected_nodes_.contains(path)) expected_nodes_[path] = disk_node(path);
    auto result = expected_nodes_.at(path);
    for (const auto& op : operations_) overlay(result, path, op);
    return result;
}
bool CommandTransaction::exists(const fs::path& path) { return !node(path).empty(); }

std::string CommandTransaction::read(const fs::path& original) {
    const auto state = tree(original);
    if (state.empty() || state.at(".") == "directory") throw std::runtime_error("Cannot read " + original.string());
    auto path = original;
    for (auto it = operations_.rbegin(); it != operations_.rend(); ++it) {
        if (it->kind == FileOperation::Kind::Write && it->path == path) return it->after_bytes;
        if (it->kind == FileOperation::Kind::Move && below(path, it->destination))
            path = (it->path / path.lexically_relative(it->destination)).lexically_normal();
    }
    if (fs::file_size(path) > max_command_bytes) throw std::runtime_error("Affected file exceeds the 64 MiB backup limit: " + path.string());
    const auto bytes = read_bytes(path);
    if (WorkspaceStore::hash_bytes(bytes) != state.at(".")) conflict(path);
    return bytes;
}

std::vector<fs::path> CommandTransaction::children(const fs::path& path) {
    std::vector<fs::path> result;
    validate_path(path);
    if (!expected_children_.contains(path)) expected_children_[path] = disk_children(path);
    auto entries = expected_children_.at(path);
    for (const auto& op : operations_) overlay(entries, path, op);
    for (const auto& [key, value] : entries) {
        (void)value;
        if (key != "." && key.parent_path().empty()) result.push_back(path / key);
    }
    return result;
}

void CommandTransaction::stage(FileOperation op) {
    bytes_ += op.before_bytes.size() + op.after_bytes.size();
    if (bytes_ > max_command_bytes) throw std::runtime_error("Command exceeds the 64 MiB affected-file backup limit. Split this action into smaller commands.");
    operations_.push_back(std::move(op));
}

void CommandTransaction::mkdir(const fs::path& path) {
    if (path_key(path) == path_key(root_)) return;
    const auto current = node(path);
    if (!current.empty()) {
        if (current.at(".") != "directory") conflict(path);
        return;
    }
    mkdir(path.parent_path());
    stage({FileOperation::Kind::Directory, path, {}, {}, {{".", "directory"}}, {}, {}});
}

void CommandTransaction::write(const fs::path& path, const std::string& bytes, const std::string& hash) {
    const auto before = tree(path);
    if (!hash.empty() && (before.empty() || before.at(".") != hash)) conflict(path);
    if (before.empty() && !hash.empty()) conflict(path);
    const auto original = before.empty() ? std::string{} : read(path);
    if (!before.empty() && original == bytes) return;
    mkdir(path.parent_path());
    stage({FileOperation::Kind::Write, path, {}, before, {{".", WorkspaceStore::hash_bytes(bytes)}}, original, bytes});
}

void CommandTransaction::rmdir(const fs::path& path) {
    const FileTree empty_directory{{".", "directory"}};
    if (!same_tree(tree(path), empty_directory)) conflict(path);
    stage({FileOperation::Kind::Directory, path, {}, empty_directory, {}, {}, {}});
}

void CommandTransaction::erase_file(const fs::path& path) {
    const auto before = tree(path);
    if (before.empty()) conflict(path);
    stage({FileOperation::Kind::Write, path, {}, before, {}, read(path), {}});
}

void CommandTransaction::move(const fs::path& source, const fs::path& destination) {
    if (source == destination) return;
    const auto before = tree(source);
    if (before.empty() || exists(destination) || below(destination, source)) conflict(destination);
    mkdir(destination.parent_path());
    stage({FileOperation::Kind::Move, source, destination, before, before, {}, {}});
}

void CommandTransaction::copy_tree(const fs::path& source, const fs::path& destination) {
    const auto contents = tree(source);
    if (contents.empty()) return;
    if (exists(destination)) conflict(destination);
    for (const auto& [path, hash] : contents) {
        const auto target = path == "." ? destination : (destination / path).lexically_normal();
        if (hash == "directory") mkdir(target);
        else write(target, read((source / path).lexically_normal()));
    }
}

bool CommandTransaction::commit(CommandChange& change, std::string& error) {
    fs::path evidence;
    size_t applied = 0;
    try {
        for (const auto& [path, expected] : expected_) if (!same_tree(disk_tree(path), expected)) conflict(path);
        for (const auto& [path, expected] : expected_nodes_) if (!same_tree(disk_node(path), expected)) conflict(path);
        for (const auto& [path, expected] : expected_children_) if (!same_tree(disk_children(path), expected)) conflict(path);
        if (operations_.empty()) return true;
        evidence = write_evidence(root_, operations_);
        for (const auto& op : operations_) { apply(op, false); ++applied; }
        complete_evidence(evidence);
        change.operations = operations_;
        change.evidence.push_back(evidence);
        change.bytes = bytes_;
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
    }
    try {
        while (applied > 0) { apply(inverse(operations_[applied - 1]), true); --applied; }
        if (!evidence.empty()) fs::remove(evidence);
    } catch (const std::exception& failure) {
        error += " Rollback incomplete: " + std::string(failure.what()) + ". Recovery evidence retained at " + evidence.string();
    }
    return false;
}

bool CommandTransaction::replay(const fs::path& root, const CommandChange& change, bool forward, std::string& error) {
    try {
        CommandTransaction transaction(root);
        auto operations = change.operations;
        if (!forward) {
            std::reverse(operations.begin(), operations.end());
            for (auto& op : operations) op = inverse(std::move(op));
        }
        for (const auto& op : operations) {
            if (!same_tree(transaction.tree(op.path), op.before)) conflict(op.path);
            if (op.kind == FileOperation::Kind::Move && transaction.exists(op.destination)) conflict(op.destination);
            transaction.stage(op);
        }
        CommandChange replayed;
        if (!transaction.commit(replayed, error)) return false;
        prune(replayed);
        return true;
    } catch (const std::exception& failure) { error = failure.what(); return false; }
}

void CommandTransaction::prune(const CommandChange& change) {
    for (const auto& path : change.evidence) { std::error_code ignored; fs::remove(path, ignored); }
}
} // namespace todobench
