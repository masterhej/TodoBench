// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/workspace_controller.h"
#include "domain/recurrence.h"
#include "domain/time_types.h"
#include "storage/front_matter_codec.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>

using namespace todobench;

namespace {

void write_text(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << content;
}

std::size_t history_markdown_count(const std::filesystem::path& root) {
    std::size_t snapshot_files = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root / ".todobench" / "history")) {
        if (entry.is_regular_file() && entry.path().extension() == ".md") ++snapshot_files;
    }
    return snapshot_files;
}

std::string expected_weekly_due_yaml() {
    // Fixed-calendar recurrence skips missed occurrences *through* completion date (inclusive).
    // Compute expected via the same recurrence engine to avoid date-sensitive hardcoding.
    RecurrenceRule rule;
    rule.enabled = true;
    rule.unit = RecurrenceUnit::Weeks;
    rule.interval = 1;
    const auto anchor = ZonedDateTime::from_civil(CivilDate{2026, 9, 4}, CivilTime{9, 0, 0, 0}, "UTC");
    const auto completion = ZonedDateTime::from_instant(InstantMs::now_utc(), "UTC");
    return next_occurrence(rule, anchor, completion).date.format_iso_date();
}

void verify_recurring_completion_advances(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Recurrence", error), error);
    const auto inbox = controller.snapshot().projects.begin()->first;
    std::string task_id;
    TB_VERIFY2(controller.create_task(inbox, "Recurring task", task_id, error), error);
    auto task = controller.snapshot().tasks.at(task_id);
    task.due_yaml = "2026-09-04";
    task.recurrence_yaml = "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\n";
    TB_COMPARE(controller.save_task(task).status, SaveStatus::Saved);
    TB_VERIFY2(controller.complete_task(task_id, false, error), error);
    const auto& recurring = controller.snapshot().tasks.at(task_id);
    TB_COMPARE(recurring.status, TaskStatus::Todo);
    TB_COMPARE(recurring.due_yaml, expected_weekly_due_yaml());
    TB_VERIFY(recurring.completed_at.empty());
    TB_COMPARE(history_markdown_count(root), std::size_t{1});
}

void setup_hierarchy(WorkspaceController& controller, const std::filesystem::path& root,
                     std::string& inbox, std::string& second_id, std::string& parent_id, std::string& child_id) {
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Commands", error), error);
    inbox = controller.snapshot().projects.begin()->first;
    ProjectRecord second;
    second.id = "123e4567-e89b-12d3-a456-426614174020";
    second.display_name = "Second";
    second_id = second.id;
    write_text(root / "projects" / ("second--" + second.id) / "project.md", serialize_project_markdown(second));
    TB_VERIFY2(controller.refresh(error), error);
    TB_VERIFY(controller.snapshot().projects.contains(second.id));
    TB_VERIFY2(controller.create_task(inbox, "Parent", parent_id, error), error);
    TB_VERIFY2(controller.create_subtask(parent_id, "Child", child_id, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(child_id).parent_id, parent_id);
}

void apply_status_and_order(WorkspaceController& controller, const std::string& parent_id,
                            const std::string& child_id) {
    std::string error;
    TB_VERIFY2(controller.set_task_status(parent_id, TaskStatus::Done, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(parent_id).status, TaskStatus::Done);
    TB_VERIFY2(controller.set_task_status(parent_id, TaskStatus::Todo, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(parent_id).status, TaskStatus::Todo);
    TB_VERIFY2(controller.bulk_set_status({parent_id, child_id}, TaskStatus::Waiting, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(parent_id).status, TaskStatus::Waiting);
    TB_COMPARE(controller.snapshot().tasks.at(child_id).status, TaskStatus::Waiting);
    TB_VERIFY2(controller.reorder_task(child_id, 4096, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(child_id).order, 4096LL);
}

void move_child_branch(WorkspaceController& controller, const std::string& parent_id, const std::string& child_id,
                       const std::string& inbox, const std::string& second_id) {
    std::string error;
    TB_VERIFY2(controller.move_task_branch(child_id, second_id, {}, error), error);
    TB_VERIFY2(controller.refresh(error), error);
    const auto& moved = controller.snapshot().tasks.at(child_id);
    TB_COMPARE(moved.project_id, second_id);
    TB_VERIFY(moved.parent_id.empty());
    TB_COMPARE(controller.snapshot().tasks.at(parent_id).project_id, inbox);
    TB_VERIFY(std::filesystem::exists(moved.source_path));
}

void verify_duplicate_project_and_completion(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "More commands", error), error);
    const auto inbox = controller.snapshot().projects.begin()->first;
    std::string parent_id;
    std::string child_id;
    std::string copy_id;
    std::string project_id;
    TB_VERIFY2(controller.create_task(inbox, "Owner", parent_id, error), error);
    TB_VERIFY2(controller.create_subtask(parent_id, "Open child", child_id, error), error);
    TB_COMPARE(controller.unfinished_descendant_count(parent_id), 1);
    TB_VERIFY2(controller.duplicate_task(parent_id, copy_id, error), error);
    TB_VERIFY(copy_id != parent_id);
    TB_VERIFY(controller.snapshot().tasks.contains(copy_id));
    TB_VERIFY2(controller.create_project("Second", {}, project_id, error), error);
    TB_VERIFY2(controller.rename_project(project_id, "Renamed", error), error);
    TB_COMPARE(controller.snapshot().projects.at(project_id).display_name, std::string("Renamed"));
    TB_VERIFY2(controller.archive_project(project_id, true, error), error);
    TB_VERIFY(controller.snapshot().projects.at(project_id).archived);
    TB_VERIFY2(controller.complete_task(parent_id, false, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(parent_id).status, TaskStatus::Done);
    TB_COMPARE(controller.snapshot().tasks.at(child_id).status, TaskStatus::Todo);
}

void verify_reparent_and_reorder(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Drag and drop", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string first_parent;
    std::string second_parent;
    std::string first_child;
    std::string second_child;
    TB_VERIFY2(controller.create_task(project_id, "First parent", first_parent, error), error);
    TB_VERIFY2(controller.create_task(project_id, "Second parent", second_parent, error), error);
    TB_VERIFY2(controller.create_subtask(first_parent, "First child", first_child, error), error);
    TB_VERIFY2(controller.create_subtask(second_parent, "Second child", second_child, error), error);
    TB_VERIFY2(controller.move_task_branch(first_child, project_id, second_parent, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(first_child).parent_id, second_parent);
    TB_VERIFY2(controller.reorder_task(first_child, 1024, error), error);
    TB_VERIFY2(controller.reorder_task(second_child, 2048, error), error);
    TB_VERIFY2(controller.refresh(error), error);
    const auto& moved = controller.snapshot().tasks.at(first_child);
    const auto& following = controller.snapshot().tasks.at(second_child);
    TB_COMPARE(moved.parent_id, second_parent);
    TB_COMPARE(moved.project_id, project_id);
    TB_VERIFY(moved.order < following.order);
    TB_VERIFY(std::filesystem::exists(moved.source_path));
}

void verify_recurring_completion_undo_restores(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Undo recurrence", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string task_id;
    TB_VERIFY2(controller.create_task(project_id, "Recurring", task_id, error), error);
    auto task = controller.snapshot().tasks.at(task_id);
    task.due_yaml = "2026-09-04";
    task.recurrence_yaml = "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\n";
    TB_COMPARE(controller.save_task(task).status, SaveStatus::Saved);
    TB_VERIFY2(controller.complete_task(task_id, false, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(task_id).status, TaskStatus::Todo);
    TB_COMPARE(controller.snapshot().tasks.at(task_id).due_yaml, expected_weekly_due_yaml());
    TB_VERIFY2(controller.undo_last_completion(error), error);
    const auto restored = controller.snapshot().tasks.at(task_id);
    TB_COMPARE(restored.status, TaskStatus::Todo);
    TB_COMPARE(restored.due_yaml, std::string("2026-09-04"));
    TB_VERIFY(restored.recurrence_yaml.find("enabled: true") != std::string::npos);
    TB_COMPARE(history_markdown_count(root), std::size_t{0});
}

void verify_recurring_branch_reset(const std::filesystem::path& root) {
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(root, "Recurring branch", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string parent_id;
    std::string child_id;
    TB_VERIFY2(controller.create_task(project_id, "Repeating parent", parent_id, error), error);
    TB_VERIFY2(controller.create_subtask(parent_id, "Repeating child", child_id, error), error);
    auto parent = controller.snapshot().tasks.at(parent_id);
    parent.due_yaml = "2026-09-04";
    parent.recurrence_yaml = "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\nreset_checklist: true\n";
    parent.body = "\n- [x] Parent item\n";
    TB_COMPARE(controller.save_task(parent).status, SaveStatus::Saved);
    auto child = controller.snapshot().tasks.at(child_id);
    child.status = TaskStatus::InProgress;
    child.previous_open_status = TaskStatus::Todo;
    child.completed_at.clear();
    child.body = "\nNotes\n- [X] Child item\n- [ ] Keep this\n";
    TB_COMPARE(controller.save_task(child).status, SaveStatus::Saved);
    TB_VERIFY2(controller.complete_task(parent_id, true, error), error);
    const auto& reset_parent = controller.snapshot().tasks.at(parent_id);
    const auto& reset_child = controller.snapshot().tasks.at(child_id);
    TB_COMPARE(reset_parent.due_yaml, expected_weekly_due_yaml());
    TB_COMPARE(reset_parent.status, TaskStatus::Todo);
    TB_VERIFY(reset_parent.body.find("- [ ] Parent item") != std::string::npos);
    TB_COMPARE(reset_child.status, TaskStatus::InProgress);
    TB_VERIFY(reset_child.completed_at.empty());
    TB_VERIFY(reset_child.body.find("- [ ] Child item") != std::string::npos);
    TB_VERIFY(reset_child.body.find("- [ ] Keep this") != std::string::npos);
}

void verify_reopening_restores_previous_status(WorkspaceController& controller, const std::string& id) {
    std::string error;
    TB_VERIFY2(controller.set_task_status(id, TaskStatus::InProgress, error), error);
    TB_VERIFY2(controller.complete_task(id, false, error), error);
    TB_VERIFY2(controller.set_task_status(id, TaskStatus::Todo, error), error);
    TB_COMPARE(controller.snapshot().tasks.at(id).status, TaskStatus::InProgress);
}

void verify_explicit_status_respects_choice(WorkspaceController& controller, const std::string& id) {
    std::string error;
    TB_VERIFY2(controller.complete_task(id, false, error), error);
    TB_VERIFY2(controller.set_task_status(id, TaskStatus::Todo, error, false), error);
    TB_COMPARE(controller.snapshot().tasks.at(id).status, TaskStatus::Todo);
    TB_VERIFY2(controller.complete_task(id, false, error), error);
    TB_VERIFY2(controller.bulk_set_status({id}, TaskStatus::Waiting, error), error);
    TB_VERIFY2(controller.refresh(error), error);
    TB_COMPARE(controller.snapshot().tasks.at(id).status, TaskStatus::Waiting);
    TB_VERIFY(controller.snapshot().tasks.at(id).completed_at.empty());
}

}  // namespace

TB_TEST(recurringCompletionSnapshotsAndAdvances) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_recurring_completion_advances(temporary.path() / "workspace");
}

TB_TEST(hierarchyAndBulkCommandsPersist) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    WorkspaceController controller;
    std::string inbox;
    std::string second_id;
    std::string parent_id;
    std::string child_id;
    setup_hierarchy(controller, temporary.path() / "workspace", inbox, second_id, parent_id, child_id);
    apply_status_and_order(controller, parent_id, child_id);
    move_child_branch(controller, parent_id, child_id, inbox, second_id);
}

TB_TEST(duplicateProjectAndBranchCompletionPersist) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_duplicate_project_and_completion(temporary.path() / "workspace");
}

TB_TEST(reparentAndReorderPersist) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_reparent_and_reorder(temporary.path() / "workspace");
}

TB_TEST(recurringCompletionUndoRestoresHistory) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_recurring_completion_undo_restores(temporary.path() / "workspace");
}

TB_TEST(recurringBranchResetsCompletedDescendants) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    verify_recurring_branch_reset(temporary.path() / "workspace");
}

TB_TEST(nestedProjectCreationPersistsParent) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    WorkspaceController controller;
    std::string error;
    const auto root = temporary.path() / "workspace";
    TB_VERIFY2(controller.create_workspace(root, "Nested projects", error), error);
    const auto parent_id = controller.snapshot().projects.begin()->first;
    std::string child_id;
    TB_VERIFY2(controller.create_project("Child", parent_id, child_id, error), error);
    const auto child = controller.snapshot().projects.find(child_id);
    TB_VERIFY(child != controller.snapshot().projects.end());
    TB_COMPARE(child->second.parent_id, parent_id);
    TB_VERIFY(std::filesystem::exists(child->second.source_path));
}

TB_TEST(completeAndStopRepeatingRemovesRule) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    WorkspaceController controller;
    std::string error;
    TB_VERIFY2(controller.create_workspace(temporary.path() / "workspace", "Stop repeating", error), error);
    const auto project_id = controller.snapshot().projects.begin()->first;
    std::string task_id;
    TB_VERIFY2(controller.create_task(project_id, "Repeating", task_id, error), error);
    auto task = controller.snapshot().tasks.at(task_id);
    task.due_yaml = "2026-09-04";
    task.recurrence_yaml = "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\n";
    TB_COMPARE(controller.save_task(task).status, SaveStatus::Saved);
    TB_VERIFY2(controller.complete_and_stop_repeating(task_id, false, error), error);
    const auto& completed = controller.snapshot().tasks.at(task_id);
    TB_COMPARE(completed.status, TaskStatus::Done);
    TB_COMPARE(completed.recurrence_yaml, std::string("null"));
}

TB_TEST(explicitStatusAndBulkWaitingRespectChosenState) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    WorkspaceController controller;
    std::string error;
    const auto root = temporary.path() / "status";
    TB_VERIFY2(controller.create_workspace(root, "Status", error), error);
    std::string id;
    TB_VERIFY2(controller.create_task(controller.snapshot().projects.begin()->first, "Task", id, error), error);
    verify_reopening_restores_previous_status(controller, id);
    verify_explicit_status_respects_choice(controller, id);
}

TB_TEST_MAIN()
