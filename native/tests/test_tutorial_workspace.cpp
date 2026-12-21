// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter.h"
#include "domain/time_types.h"
#include "storage/settings_codec.h"
#include "storage/workspace_archive.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <variant>

using namespace todobench;

namespace {
std::string read(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

bool count_tutorial_attachments(const TaskRecord& task, int& attachments) {
    const auto assets = std::filesystem::path(task.source_path).parent_path() / "assets";
    if (!std::filesystem::exists(assets)) return true;
    for (const auto& file : std::filesystem::directory_iterator(assets)) {
        if (task.body.find("assets/" + file.path().filename().string()) == std::string::npos) return false;
        if (read(file.path()).find("tutorial attachment") == std::string::npos) return false;
        ++attachments;
    }
    return true;
}

bool tutorial_tasks_are_valid(const WorkspaceSnapshot& snapshot) {
    const auto today = CivilDate::current_local_date();
    std::set<TaskStatus> states;
    int children = 0;
    int repeating = 0;
    int attachments = 0;
    for (const auto& [id, task] : snapshot.tasks) {
        if (!is_valid_uuid(id) || task.body.empty() || task.created_at.empty()) return false;
        if (YAML::Load(task.reminders_yaml).size() != 0) return false;
        states.insert(task.status);
        children += !task.parent_id.empty();
        if (YAML::Load(task.recurrence_yaml).IsMap()) {
            ++repeating;
            const auto due = CivilDate::parse_iso_date(task.due_yaml);
            if (!due.valid() || due <= today) return false;
        }
        if (!count_tutorial_attachments(task, attachments)) return false;
    }
    return states.size() == 5 && children == 2 && repeating == 1 && attachments == 1;
}

bool tutorial_settings_are_valid(const std::filesystem::path& root, const WorkspaceSnapshot& snapshot) {
    const auto loaded = load_settings(root / "settings.json");
    if (!std::holds_alternative<Settings>(loaded)) return false;
    const auto& settings = std::get<Settings>(loaded);
    if (settings.tag_colors.empty() || settings.saved_views.size() != 2 || settings.open_view_tabs.size() != 4) {
        return false;
    }
    const auto& active = settings.open_view_tabs.at(static_cast<std::size_t>(settings.active_view_tab));
    if (!snapshot.tasks.contains(active.selected_task_id)) return false;
    const auto& welcome = snapshot.tasks.at(active.selected_task_id);
    if (!welcome.title.starts_with("01 Start here")) return false;
    if (!matches_filter(welcome, compile_filter(active.filter_expression).spec, snapshot.projects)) return false;
    for (const auto& view : settings.saved_views) {
        const auto compiled = compile_filter(view.filter_expression);
        if (!compiled.error.empty()) return false;
        const auto matches = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(), [&](const auto& pair) {
            return matches_filter(pair.second, compiled.spec, snapshot.projects);
        });
        if (!matches) return false;
    }
    return true;
}

bool projects_are_valid(const WorkspaceSnapshot& snapshot) {
    int nested = 0;
    for (const auto& [id, project] : snapshot.projects) {
        nested += !project.parent_id.empty();
        if (project.display_name != "Inbox") continue;
        for (const auto& task_entry : snapshot.tasks) {
            if (task_entry.second.project_id == id) return false;
        }
    }
    return nested == 1;
}

bool same_files(const std::filesystem::path& left, const std::filesystem::path& right) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(left)) {
        if (!entry.is_regular_file()) continue;
        if (read(entry.path()) != read(right / std::filesystem::relative(entry.path(), left))) return false;
    }
    return true;
}
}  // namespace

TB_TEST(optOutIsEmpty) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "empty";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Empty").status, SaveStatus::Saved);
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.projects.size(), std::size_t(1));
    TB_VERIFY(snapshot.tasks.empty());
}

TB_TEST(optInPersistsTutorial) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "tutorial";
    std::filesystem::create_directory(root);  // Empty pre-existing destinations are supported too.
    const auto result = WorkspaceStore::create_workspace(root, "Practice", true);
    TB_COMPARE(result.status, SaveStatus::Saved);
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.projects.size(), std::size_t(3));
    TB_COMPARE(snapshot.tasks.size(), std::size_t(13));
    TB_VERIFY(snapshot.diagnostics.empty());
    TB_VERIFY(projects_are_valid(snapshot));
    TB_VERIFY(tutorial_tasks_are_valid(snapshot));
    TB_VERIFY(tutorial_settings_are_valid(root, snapshot));
}

TB_TEST(protectsExistingFiles) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    std::ofstream(root / "keep.txt") << "existing data";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Practice", true).status, SaveStatus::Error);
    TB_COMPARE(read(root / "keep.txt"), std::string("existing data"));
    TB_VERIFY(!std::filesystem::exists(root / "settings.json"));
}

TB_TEST(failureLeavesNoWorkspace) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    std::ofstream(parent / "file") << "not a directory";
    const auto root = parent / "file" / "workspace";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Practice", true).status, SaveStatus::Error);
    TB_COMPARE(read(parent / "file"), std::string("not a directory"));
    TB_COMPARE(std::distance(std::filesystem::directory_iterator(parent), std::filesystem::directory_iterator{}),
               std::ptrdiff_t(1));
}

TB_TEST(archivePreservesTutorial) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    const auto root = parent / "original";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Practice", true).status, SaveStatus::Saved);
    TB_VERIFY(WorkspaceArchive::export_workspace(root, parent / "tutorial.7z").success);
    TB_VERIFY(WorkspaceArchive::import_workspace(parent / "tutorial.7z", parent / "restored").success);
    TB_VERIFY(same_files(root, parent / "restored"));
    TB_VERIFY(WorkspaceScanner{}.scan(parent / "restored").diagnostics.empty());
}

TB_TEST_MAIN()
