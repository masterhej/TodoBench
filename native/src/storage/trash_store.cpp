// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/trash_store.h"
#include "storage/transactional_storage.h"
#include "storage/markdown_links.h"
#include "storage/archive_safety.h"
#include "storage/directory_names.h"
#include "storage/front_matter_codec.h"
#include "storage/workspace_scanner.h"
#include "domain/time_types.h"

#include <nuski/core/json.h>
#include <nuski/core/crypto.h>
#include <fstream>
#include <set>
#include <stdexcept>

namespace todobench {
namespace {
namespace fs = std::filesystem;
struct Entry {
    std::string task_id, project_id, title;
    fs::path original, stored;
    std::string project_name;
};
bool within(const fs::path& path, const fs::path& root) {
    const auto relative = fs::weakly_canonical(path).lexically_relative(fs::weakly_canonical(root));
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}
using nuski::core::JsonValue;

std::string manifest_bytes(const fs::path& workspace, const std::vector<Entry>& entries) {
    JsonValue::Array items;
    for (const auto& entry : entries) {
        items.emplace_back(JsonValue::Object{
            {"task_id", entry.task_id}, {"project_id", entry.project_id},
            {"title", entry.title}, {"project_name", entry.project_name},
            {"original", portable_path_utf8(entry.original.lexically_relative(workspace))},
            {"stored", portable_path_utf8(entry.stored.lexically_relative(workspace))}});
    }
    JsonValue::Object manifest{{"schema_version", 2}, {"deleted_at", InstantMs::now_utc().format_iso_utc_sec()}};
    manifest["items"] = std::move(items);
    return JsonValue(std::move(manifest)).serialize(4) + '\n';
}

void validate_entry(const Entry& entry, int version) {
    if (!is_valid_uuid(entry.task_id) || entry.original.empty() || entry.stored.empty())
        throw std::runtime_error("Invalid Trash item identity or path");
    if (version == 2 && (!is_valid_uuid(entry.project_id) || entry.original.is_absolute() || entry.stored.is_absolute()))
        throw std::runtime_error("Invalid version 2 Trash project identity or relative path");
}
template<class T>
const T* member(const JsonValue::Object& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : it->second.getIf<T>();
}

std::string string_field(const JsonValue::Object& object, const char* key) {
    const auto* text = member<std::string>(object, key);
    return text ? *text : "";
}

Entry parse_item(const JsonValue& value) {
    const auto* item = value.getIf<JsonValue::Object>();
    if (!item) throw std::runtime_error("Invalid Trash item");
    return {string_field(*item, "task_id"), string_field(*item, "project_id"), string_field(*item, "title"),
            path_from_utf8(string_field(*item, "original")), path_from_utf8(string_field(*item, "stored")),
            string_field(*item, "project_name")};
}

void resolve_paths(Entry& entry, int version, const fs::path& workspace, const fs::path& bundle,
                   std::set<std::string>& stored_paths) {
    if (!entry.original.is_absolute()) entry.original = workspace / entry.original;
    entry.stored = entry.stored.is_absolute() ? bundle / "items" / entry.stored.filename() : workspace / entry.stored;
    if (!within(entry.stored, bundle / "items") || !stored_paths.insert(portable_path_utf8(entry.stored.lexically_normal())).second)
        throw std::runtime_error("Unsafe Trash item path in " + bundle.string());
    if (version == 2 && !within(entry.original, workspace / "projects")) throw std::runtime_error("Unsafe original Trash path");
}

std::vector<Entry> parse_manifest(const fs::path& bundle, const std::string& bytes, std::string* deleted_at = nullptr) {
    const auto workspace = bundle.parent_path().parent_path().parent_path();
    const auto document = JsonValue::parse(bytes);
    const auto* object = document ? document->getIf<JsonValue::Object>() : nullptr;
    const auto* schema = object ? member<std::int64_t>(*object, "schema_version") : nullptr;
    const auto* items = object ? member<JsonValue::Array>(*object, "items") : nullptr;
    if (!items || !schema || (*schema != 1 && *schema != 2))
        throw std::runtime_error("Invalid Trash manifest: " + (bundle / "manifest.json").string());
    const int version = static_cast<int>(*schema);
    if (deleted_at) *deleted_at = string_field(*object, "deleted_at");
    std::vector<Entry> entries;
    std::set<std::string> ids, stored_paths;
    for (const auto& value : *items) {
        auto entry = parse_item(value);
        validate_entry(entry, version);
        if (!ids.insert(entry.task_id).second)
            throw std::runtime_error("Invalid or duplicate Trash item in " + bundle.string());
        resolve_paths(entry, version, workspace, bundle, stored_paths);
        entries.push_back(std::move(entry));
    }
    if (entries.empty()) throw std::runtime_error("Empty Trash manifest: " + bundle.string());
    return entries;
}
fs::path inbox_directory(const fs::path& root, const WorkspaceSnapshot& snapshot, CommandTransaction& transaction) {
    for (const auto& [id, project] : snapshot.projects) {
        (void)id;
        if (project.parent_id.empty() && directory_key(project.display_name) == "inbox" && !project.archived)
            return fs::path(project.source_path).parent_path() / "tasks";
    }
    ProjectRecord project;
    project.id = nuski::core::uuidV4();
    project.display_name = "Inbox";
    const auto directory = allocate_directory(root / "projects", project.display_name, "project");
    project.source_path = (directory / "project.md").string();
    transaction.write(project.source_path, serialize_project_markdown(project));
    transaction.mkdir(directory / "tasks");
    return directory / "tasks";
}
fs::path owner_directory(const Entry& entry, const WorkspaceSnapshot& snapshot) {
    const auto owner = snapshot.projects.find(entry.project_id);
    if (owner != snapshot.projects.end()) return fs::path(owner->second.source_path).parent_path() / "tasks";
    // Legacy manifests have no project ID; accept only an existing registered project.
    if (entry.project_id.empty()) for (const auto& [id, project] : snapshot.projects) {
        (void)id;
        const auto directory = fs::path(project.source_path).parent_path() / "tasks";
        if (directory == entry.original.parent_path()) return directory;
    }
    return {};
}
bool portable_collision(const fs::path& directory, const fs::path& destination, CommandTransaction& transaction) {
    for (const auto& child : transaction.children(directory))
        if (directory_key(portable_path_utf8(child.filename())) == directory_key(portable_path_utf8(destination.filename()))) return true;
    return false;
}
fs::path restore_destination(const Entry& entry, const WorkspaceSnapshot& snapshot, const fs::path& fallback, CommandTransaction& transaction) {
    auto directory = owner_directory(entry, snapshot);
    if (directory.empty()) directory = fallback;
    const auto parsed = parse_task_markdown((entry.stored / "task.md").string(), transaction.read(entry.stored / "task.md"));
    const auto* task = std::get_if<TaskRecord>(&parsed);
    if (!task || task->id != entry.task_id || snapshot.tasks.contains(entry.task_id))
        throw std::runtime_error("Trash task identity conflict: " + entry.stored.string());
    auto destination = directory / entry.original.filename();
    const bool portable = validate_archive_entry({portable_path_utf8(destination.filename()), ArchiveEntryType::Directory}).valid;
    if (!portable || portable_collision(directory, destination, transaction)) destination = allocate_directory(directory, task->title, "task");
    return destination;
}
std::string owning_project_id(const TaskRecord& task, CommandTransaction& transaction) {
    const auto path = fs::path(task.source_path).parent_path().parent_path().parent_path() / "project.md";
    const auto parsed = parse_project_markdown(path.string(), transaction.read(path));
    const auto* project = std::get_if<ProjectRecord>(&parsed);
    if (!project || !is_valid_uuid(project->id)) throw std::runtime_error("Trash task has no valid owning project");
    if (!task.project_id.empty() && task.project_id != project->id) throw std::runtime_error("Task's owning project changed before Trash");
    return project->id;
}

void validate_bundle(const std::vector<Entry>& entries) {
    for (const auto& entry : entries)
        if (!fs::is_directory(entry.stored) || !fs::is_regular_file(entry.stored / "task.md"))
            throw std::runtime_error("Missing task in Trash bundle: " + entry.stored.string());
}

} // namespace

TrashStore::TrashStore(fs::path root) : root_(std::move(root) / ".todobench" / "trash") {}

TrashResult TrashStore::move_to_trash(const std::vector<TaskRecord>& tasks) {
    if (tasks.empty()) return {TrashStatus::Error, {}, "no tasks selected", 0, 0};
    const auto root = root_.parent_path().parent_path();
    const auto id = nuski::core::uuidV4();
    const auto bundle = root_ / id;
    const auto saved = storage_command(root, [&](CommandTransaction& transaction) {
        std::vector<Entry> entries;
        std::set<std::string> occupied;
        for (const auto& task : tasks) {
            if (!within(task.source_path, root / "projects")) throw std::runtime_error("Task is outside workspace projects");
            if (WorkspaceStore::hash_bytes(transaction.read(task.source_path)) != task.source_hash) throw std::runtime_error("Task changed before Trash");
            entries.push_back({task.id, owning_project_id(task, transaction), task.title, fs::path(task.source_path).parent_path(),
                bundle / "items" / path_from_utf8(allocate_directory_name(task.title, "task", occupied)), {}});
        }
        const auto snapshot = WorkspaceScanner{}.scan(root);
        for (auto& entry : entries) {
            const auto project = snapshot.projects.find(entry.project_id);
            if (project != snapshot.projects.end()) entry.project_name = project->second.display_name;
        }
        const auto bytes = manifest_bytes(root, entries);
        parse_manifest(bundle, bytes);
        transaction.write(bundle / "manifest.json", bytes); // Committed durably before the first move.
        for (const auto& entry : entries) transaction.move(entry.original, entry.stored);
        return SaveResult{SaveStatus::Saved, {}, {}};
    });
    return {saved.status == SaveStatus::Saved ? TrashStatus::Succeeded : TrashStatus::Error, id, saved.message,
        saved.status == SaveStatus::Saved ? static_cast<int>(tasks.size()) : 0, 0};
}

TrashResult TrashStore::restore(const std::string& id, const fs::path& fallback_tasks) {
    (void)fallback_tasks; // Compatibility API: fallback must be resolved from project records.
    if (id.empty() || fs::path(id).filename().string() != id || id == "." || id == "..") return {TrashStatus::Error, id, "invalid trash id", 0, 0};
    const auto root = root_.parent_path().parent_path();
    const auto bundle = root_ / id;
    int relocated = 0, affected = 0;
    const auto result = storage_command(root, [&](CommandTransaction& transaction) {
        const auto manifest = bundle / "manifest.json";
        const auto entries = parse_manifest(bundle, transaction.read(manifest));
        const auto snapshot = WorkspaceScanner{}.scan(root);
        fs::path fallback;
        DirectoryMoves moves;
        DirectoryMoves project_moves;
        std::vector<fs::path> destinations;
        for (const auto& entry : entries) {
            const auto owner = owner_directory(entry, snapshot);
            if (owner.empty() && fallback.empty()) fallback = inbox_directory(root, snapshot, transaction);
            const auto destination = restore_destination(entry, snapshot, fallback, transaction);
            if (destination != entry.original) ++relocated;
            moves.emplace_back(entry.original, destination);
            if (!owner.empty()) project_moves.emplace_back(entry.original.parent_path().parent_path(), owner.parent_path());
            destinations.push_back(destination);
            // Staging this move reserves the actual destination for subsequent restored items.
            transaction.move(entry.stored, destination);
        }
        moves.insert(moves.end(), project_moves.begin(), project_moves.end());
        rewrite_workspace_links(root, moves, false);
        for (size_t index = 0; index < entries.size(); ++index) {
            const auto path = destinations[index] / "task.md";
            const auto original = transaction.read(path);
            transaction.write(path, rewrite_document_links(original, entries[index].original / "task.md", root, moves));
        }
        transaction.rmdir(bundle / "items");
        transaction.erase_file(manifest);
        transaction.rmdir(bundle);
        affected = static_cast<int>(entries.size());
        return SaveResult{SaveStatus::Saved, {}, {}};
    });
    return {result.status == SaveStatus::Saved ? TrashStatus::Succeeded : TrashStatus::Error, id, result.message, affected, relocated};
}

std::vector<TrashItem> TrashStore::list(std::string& error) const {
    std::vector<TrashItem> result;
    error.clear();
    std::error_code filesystem_error;
    for (fs::directory_iterator it(root_, filesystem_error), end; !filesystem_error && it != end; it.increment(filesystem_error)) {
        if (!it->is_directory()) continue;
        try {
            const auto manifest = it->path() / "manifest.json";
            std::ifstream input(manifest, std::ios::binary);
            if (!input) throw std::runtime_error("Missing Trash manifest: " + manifest.string());
            const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            std::string deleted_at;
            const auto entries = parse_manifest(it->path(), bytes, &deleted_at);
            validate_bundle(entries);
            TrashItem item{it->path().filename().string(), static_cast<int>(entries.size()), manifest, {}, {}, {}};
            item.title = entries.front().title;
            item.deleted_at = std::move(deleted_at);
            for (const auto& entry : entries) {
                const auto project = entry.project_name.empty() ? entry.original.parent_path().parent_path().filename().string() : entry.project_name;
                item.preview += entry.title + " — " + project + "\n";
            }
            result.push_back(std::move(item));
        } catch (const std::exception& failure) {
            if (!error.empty()) error += '\n';
            error += failure.what();
        }
    }
    return result;
}
} // namespace todobench
