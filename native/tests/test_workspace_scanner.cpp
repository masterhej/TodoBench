// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter.h"
#include "storage/front_matter_codec.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace todobench;

namespace {
void write_text(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << content;
}

std::string project_file(const std::string& id) {
    return "---\nkind: project\nid: " + id + "\ndisplay_name: Inbox\n---\n";
}

std::string task_file(const std::string& id, const std::string& parent = {}) {
    return "---\nkind: task\nid: " + id + "\ntitle: Task\nparent_id: " + (parent.empty() ? "null" : parent) +
           "\nstatus: todo\npriority: normal\n---\nNotes\n";
}
}  // namespace

TB_TEST(createsInboxWorkspace) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "workspace";
    const auto result = WorkspaceStore::create_workspace(root, "Test Workspace");
    TB_COMPARE(result.status, SaveStatus::Saved);
    const auto snapshot = WorkspaceScanner{}.scan(root);
    if (snapshot.projects.size() != 1) {
        for (const auto& diagnostic : snapshot.diagnostics) {
            std::cerr << diagnostic.path << ": " << diagnostic.message << '\n';
        }
    }
    TB_COMPARE(snapshot.projects.size(), std::size_t(1));
    TB_VERIFY(snapshot.diagnostics.empty());
}

TB_TEST(refusesToCreateOverExistingFiles) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "workspace";
    write_text(root / "keep-me.txt", "valuable data\n");
    const auto result = WorkspaceStore::create_workspace(root, "Unsafe Workspace");
    TB_COMPARE(result.status, SaveStatus::Error);
    TB_VERIFY(result.message.find("empty") != std::string::npos);
    TB_VERIFY(std::filesystem::exists(root / "keep-me.txt"));
    TB_VERIFY(!std::filesystem::exists(root / "settings.json"));
}

TB_TEST(recordsNestedProjectRelationships) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto parent_directory = root / "projects" / "parent--project";
    const auto child_directory = parent_directory / "projects" / "child--project";
    const std::string parent_id = "123e4567-e89b-12d3-a456-426614174020";
    const std::string child_id = "123e4567-e89b-12d3-a456-426614174021";
    write_text(parent_directory / "project.md", project_file(parent_id));
    write_text(child_directory / "project.md", project_file(child_id));
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.projects.size(), std::size_t(2));
    TB_COMPARE(snapshot.projects.at(child_id).parent_id, parent_id);
    const std::string task_id = "123e4567-e89b-12d3-a456-426614174022";
    write_text(child_directory / "tasks" / "nested--task" / "task.md", task_file(task_id));
    const auto with_task = WorkspaceScanner{}.scan(root);
    const auto compiled = compile_filter("project:" + parent_id);
    TB_VERIFY(compiled.error.empty());
    TB_VERIFY(matches_filter(with_task.tasks.at(task_id), compiled.spec, with_task.projects));
    auto direct_only = compiled.spec;
    direct_only.include_subprojects = false;
    TB_VERIFY(!matches_filter(with_task.tasks.at(task_id), direct_only, with_task.projects));
}

TB_TEST(reportsDuplicateIdsAndBrokenParents) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto project = root / "projects" / "inbox--project";
    write_text(project / "project.md", project_file("123e4567-e89b-12d3-a456-426614174001"));
    write_text(project / "tasks" / "one--task" / "task.md",
               task_file("123e4567-e89b-12d3-a456-426614174010", "123e4567-e89b-12d3-a456-426614174099"));
    write_text(project / "tasks" / "two--task" / "task.md", task_file("123e4567-e89b-12d3-a456-426614174011"));
    write_text(project / "tasks" / "three--task" / "task.md", task_file("123e4567-e89b-12d3-a456-426614174011"));
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.tasks.size(), std::size_t(2));
    TB_VERIFY(snapshot.diagnostics.size() >= 2);
}

TB_TEST_MAIN()
