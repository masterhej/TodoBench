// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/workspace_controller.h"
#include "storage/external_reconciler.h"
#include "storage/front_matter_codec.h"
#include "storage/history_store.h"
#include "storage/login_item.h"
#include "storage/machine_state.h"
#include "storage/recovery_journal.h"
#include "storage/trash_store.h"
#include "storage/workspace_lock.h"
#include "storage/workspace_monitor.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <nuski/core/event_loop.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <variant>

using namespace todobench;

namespace {

void write_text(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << content;
}

TaskRecord task_at(const std::filesystem::path& path, const std::string& id) {
    TaskRecord task;
    task.id = id;
    task.title = "Task";
    task.source_path = path.string();
    task.body = "\nNotes\n";
    task.created_at = "2026-09-04T00:00:00Z";
    task.updated_at = task.created_at;
    task.revision = "123e4567-e89b-12d3-a456-426614174099";
    return task;
}

void create_task_bundle(const std::filesystem::path& path, const std::string& id) {
    auto task = task_at(path / "task.md", id);
    write_text(task.source_path, serialize_task_markdown(task));
    write_text(path / "assets" / "note.txt", "attachment bytes");
}

template <typename Predicate>
bool pump_until(nuski::EventLoop& loop, Predicate&& predicate, int timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!predicate()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int slice = static_cast<int>(std::min<std::int64_t>(remaining, 25));
        loop.runOnce(std::max(1, slice));
    }
    return true;
}

void pump_for(nuski::EventLoop& loop, int duration_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(duration_ms);
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int slice = static_cast<int>(std::min<std::int64_t>(remaining, 25));
        loop.runOnce(std::max(1, slice));
    }
}

struct ScopedEnvVar {
    std::string name;
    std::optional<std::string> previous;

    ScopedEnvVar(std::string var_name, const std::string& value) : name(std::move(var_name)) {
        if (const char* current = std::getenv(name.c_str()); current != nullptr) {
            previous = current;
        }
        set_value(value);
    }

    ~ScopedEnvVar() {
        if (previous.has_value()) {
            set_value(*previous);
        } else {
            unset_value();
        }
    }

    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

private:
    void set_value(const std::string& value) const {
#ifdef _WIN32
        _putenv_s(name.c_str(), value.c_str());
#else
        ::setenv(name.c_str(), value.c_str(), 1);
#endif
    }

    void unset_value() const {
#ifdef _WIN32
        _putenv_s(name.c_str(), "");
#else
        ::unsetenv(name.c_str());
#endif
    }
};

struct MachineStateScope {
    explicit MachineStateScope(const std::filesystem::path& state_dir) {
        set_machine_state_directory(state_dir);
    }
    ~MachineStateScope() { set_machine_state_directory({}); }

    MachineStateScope(const MachineStateScope&) = delete;
    MachineStateScope& operator=(const MachineStateScope&) = delete;
};

void verify_controller_conflict_resolution(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Conflicts", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string task_id;
    TB_VERIFY2(controller.create_task(project_id, "Local title", task_id, error), error);
    auto local = controller.snapshot().tasks.at(task_id);
    local.body = "\nLocal notes\n";
    TB_COMPARE(controller.save_task(local).status, SaveStatus::Saved);
    const auto disk_path = std::filesystem::path(local.source_path);
    auto disk = local;
    disk.title = "Disk title";
    disk.body = "\nDisk notes\n";
    write_text(disk_path, serialize_task_markdown(disk));
    TB_VERIFY2(
        controller.resolve_task_conflict(local, ConflictResolution::UseMerged, "\nMerged notes\n", error),
        error);
    std::ifstream input(disk_path, std::ios::binary);
    const auto bytes = std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto parsed = parse_task_markdown(disk_path.string(), bytes);
    TB_VERIFY(!std::holds_alternative<CodecError>(parsed));
    const auto& resolved = std::get<TaskRecord>(parsed);
    const auto conflicts = root / ".todobench" / "conflicts";
    TB_COMPARE(resolved.title, std::string("Local title"));
    TB_COMPARE(resolved.body, std::string("\nMerged notes\n"));
    TB_VERIFY(!std::filesystem::exists(conflicts)
              || std::filesystem::directory_iterator(conflicts) == std::filesystem::directory_iterator{});
}

bool monitor_ignores_unchanged_workspace(const std::filesystem::path& root) {
    write_text(root / "settings.json", "{}");
    nuski::EventLoop loop;
    WorkspaceMonitor monitor(&loop);
    int notifications = 0;
    monitor.set_scan_interval(50);
    monitor.start(root, [&notifications] { ++notifications; });
    pump_for(loop, 250);
    monitor.stop();
    return notifications == 0;
}

bool monitor_notifies_after_task_file_change(const std::filesystem::path& root) {
    write_text(root / "task.md", "first");
    nuski::EventLoop loop;
    WorkspaceMonitor monitor(&loop);
    int notifications = 0;
    monitor.set_scan_interval(50);
    monitor.start(root, [&notifications] { ++notifications; });
    write_text(root / "task.md", "second-longer-content");
    const bool notified = pump_until(loop, [&notifications] { return notifications >= 1; }, 2000);
    monitor.stop();
    return notified;
}

bool workspace_lock_rejects_second_writer(const std::filesystem::path& root) {
    std::string error;
    WorkspaceLock first;
    WorkspaceLock second;
    if (!first.try_acquire(root, error)) return false;
    if (second.try_acquire(root, error)) return false;
    first.release();
    return second.try_acquire(root, error);
}

bool history_store_lists_task_snapshots(const std::filesystem::path& root) {
    auto task = task_at(root / "task.md", "123e4567-e89b-12d3-a456-426614174010");
    HistoryStore store(root);
    if (!store.snapshot_branch({task}, "completion-one").success) return false;
    const auto entries = store.list_for_task(task.id);
    return entries.size() == 1 && entries.front().completion_id == "completion-one"
        && !entries.front().markdown.empty();
}

void verify_import_duplicate_assigns_new_id(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Duplicates", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string task_id;
    TB_VERIFY2(controller.create_task(project_id, "Original", task_id, error), error);
    const auto original = controller.snapshot().tasks.at(task_id);
    const auto duplicate_dir =
        std::filesystem::path(original.source_path).parent_path().parent_path() / "copy--dup";
    std::filesystem::create_directories(duplicate_dir);
    const auto duplicate_path = duplicate_dir / "task.md";
    std::filesystem::copy_file(original.source_path, duplicate_path);
    TB_VERIFY2(controller.refresh(error), error);
    std::string imported_id;
    TB_VERIFY2(controller.import_duplicate_as_separate(duplicate_path.string(), imported_id, error), error);
    TB_VERIFY(imported_id != task_id);
    TB_VERIFY(controller.snapshot().tasks.contains(imported_id));
    TB_VERIFY(controller.snapshot().tasks.contains(task_id));
}

bool login_item_writes_autostart_file(const std::filesystem::path& config) {
    ScopedEnvVar xdg_config("XDG_CONFIG_HOME", config.string());
    std::string error;
    if (!set_login_item_enabled(true, error) || !login_item_enabled()) return false;
    return set_login_item_enabled(false, error) && !login_item_enabled();
}

}  // namespace

TB_TEST(journalReportsAndCompletesOperations) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    RecoveryJournal journal(temporary.path());
    std::string id;
    std::string error;
    TB_VERIFY(journal.begin("move", {"a", "b"}, id, error));
    auto pending = journal.incomplete(error);
    TB_COMPARE(pending.size(), std::size_t{1});
    TB_COMPARE(pending.front().operation, std::string("move"));
    TB_VERIFY(journal.complete(id, error));
    TB_VERIFY(journal.incomplete(error).empty());
}

TB_TEST(trashRestorePreservesAssetsAndOriginalPath) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto original = root / "projects" / "p" / "tasks" / "task--id";
    create_task_bundle(original, "123e4567-e89b-12d3-a456-426614174010");
    TrashStore trash(root);
    auto task = task_at(original / "task.md", "123e4567-e89b-12d3-a456-426614174010");
    task.source_hash = WorkspaceStore::hash_bytes(serialize_task_markdown(task));
    ProjectRecord project;
    project.id = "123e4567-e89b-12d3-a456-426614174011";
    project.display_name = "Project";
    write_text(root / "projects" / "p" / "project.md", serialize_project_markdown(project));
    task.project_id = project.id;
    const auto removed = trash.move_to_trash({task});
    TB_COMPARE(removed.status, TrashStatus::Succeeded);
    TB_VERIFY(!std::filesystem::exists(original));
    const auto restored = trash.restore(removed.id, root / "projects" / "inbox" / "tasks");
    TB_COMPARE(restored.status, TrashStatus::Succeeded);
    TB_VERIFY(std::filesystem::exists(original / "assets" / "note.txt"));
}

TB_TEST(cleanExternalChangeReloads) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "task.md";
    auto task = task_at(path, "123e4567-e89b-12d3-a456-426614174010");
    const auto original = serialize_task_markdown(task);
    write_text(path, original);
    task.source_hash = WorkspaceStore::hash_bytes(original);
    auto changed = task;
    changed.title = "Changed externally";
    write_text(path, serialize_task_markdown(changed));
    const auto result = ExternalReconciler(temporary.path()).reconcile(task, false);
    TB_COMPARE(result.change, ExternalChange::Reload);
    TB_COMPARE(result.disk_task.title, std::string("Changed externally"));
}

TB_TEST(dirtyExternalChangeCreatesConflictCopy) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "task.md";
    auto task = task_at(path, "123e4567-e89b-12d3-a456-426614174010");
    const auto original = serialize_task_markdown(task);
    write_text(path, original);
    task.source_hash = WorkspaceStore::hash_bytes(original);
    auto changed = task;
    changed.title = "Disk version";
    write_text(path, serialize_task_markdown(changed));
    const auto result = ExternalReconciler(temporary.path()).reconcile(task, true);
    TB_COMPARE(result.change, ExternalChange::Conflict);
    TB_VERIFY(std::filesystem::exists(result.conflict_path));
}

TB_TEST(conflictResolutionKeepsChosenVersion) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_controller_conflict_resolution(temporary.path() / "workspace");
}

TB_TEST(monitorAllowsProjectRename) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "workspace";
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Monitored", error), error);
    const auto project = controller.snapshot().projects.begin()->first;
    nuski::EventLoop loop;
    WorkspaceMonitor monitor(&loop);
    monitor.start(root, [] {});
    TB_VERIFY2(controller.rename_project(project, "Renamed", error), error);
    TB_VERIFY(std::filesystem::exists(controller.snapshot().projects.at(project).source_path));
    TB_VERIFY2(controller.undo(error), error);
    TB_VERIFY(std::filesystem::exists(controller.snapshot().projects.at(project).source_path));
    monitor.stop();
}

TB_TEST(monitorTracksRecordsNamedAssets) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto path = root / "projects/assets/tasks/assets/task.md";
    write_text(path, "first");
    nuski::EventLoop loop;
    WorkspaceMonitor monitor(&loop);
    int notifications = 0;
    monitor.start(root, [&] { ++notifications; });
    monitor.set_scan_interval(50);
    write_text(path, "changed task");
    TB_VERIFY(pump_until(loop, [&] { return notifications > 0; }, 2000));
    notifications = 0;
    write_text(path.parent_path() / "assets/task.md", "attachment, not a task");
    pump_for(loop, 400);
    TB_COMPARE(notifications, 0);
    monitor.stop();
}

TB_TEST(monitorIgnoresUnchangedFilesystem) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(monitor_ignores_unchanged_workspace(temporary.path()));
}

TB_TEST(monitorNotifiesWhenTaskFileChanges) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(monitor_notifies_after_task_file_change(temporary.path()));
}

TB_TEST(workspaceLockRejectsSecondWriter) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(workspace_lock_rejects_second_writer(temporary.path()));
}

TB_TEST(historyStoreListsTaskSnapshots) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(history_store_lists_task_snapshots(temporary.path()));
}

TB_TEST(importDuplicateAssignsNewTaskId) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_import_duplicate_assigns_new_id(temporary.path() / "workspace");
}

TB_TEST(loginItemWritesAutostartFile) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(login_item_writes_autostart_file(temporary.path()));
}

TB_TEST(hideToTrayRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    MachineStateScope state_scope(temporary.path());
    const auto previous = hide_to_tray_enabled();
    set_hide_to_tray_enabled(false);
    TB_VERIFY(!hide_to_tray_enabled());
    set_hide_to_tray_enabled(true);
    TB_VERIFY(hide_to_tray_enabled());
    set_hide_to_tray_enabled(previous);
}

TB_TEST_MAIN()
