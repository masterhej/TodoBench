// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter.h"
#include "domain/time_types.h"
#include "storage/sample_workspaces.h"
#include "storage/settings_codec.h"
#include "storage/workspace_archive.h"
#include "storage/workspace_scanner.h"
#include "tb_test.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <variant>

using namespace todobench;

namespace {
std::string json_string(const nuski::core::JsonValue::Object& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end()) return {};
    const auto* text = it->second.getIf<std::string>();
    return text ? *text : std::string{};
}

const nuski::core::JsonValue::Array& json_array(const nuski::core::JsonValue::Object& object, const char* key) {
    static const nuski::core::JsonValue::Array empty;
    const auto it = object.find(key);
    if (it == object.end()) return empty;
    const auto* array = it->second.getIf<nuski::core::JsonValue::Array>();
    return array ? *array : empty;
}

int count_occurrences(std::string_view text, std::string_view needle) {
    int count = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

bool usable_views(const Settings& settings, const WorkspaceSnapshot& snapshot) {
    for (const auto& view : settings.saved_views) {
        const auto filter = compile_filter(view.filter_expression);
        if (!filter.error.empty()) return false;
        const auto matches = std::any_of(snapshot.tasks.begin(), snapshot.tasks.end(), [&](const auto& pair) {
            return matches_filter(pair.second, filter.spec, snapshot.projects);
        });
        if (!matches) return false;
    }
    if (snapshot.tasks.empty()) return true;
    const auto& active = settings.open_view_tabs.at(static_cast<std::size_t>(settings.active_view_tab));
    const auto selected = snapshot.tasks.find(active.selected_task_id);
    if (selected == snapshot.tasks.end()) return false;
    return matches_filter(selected->second, compile_filter(active.filter_expression).spec, snapshot.projects);
}

bool task_assets_valid(const TaskRecord& task) {
    const auto assets = std::filesystem::path(task.source_path).parent_path() / "assets";
    if (!std::filesystem::exists(assets)) return true;
    for (const auto& file : std::filesystem::directory_iterator(assets)) {
        if (task.body.find("assets/" + file.path().filename().string()) == std::string::npos) return false;
        std::ifstream stream(file.path());
        const std::string contents{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        if (contents.empty()) return false;
    }
    return true;
}

bool sample_task_valid(const std::string& id, const TaskRecord& task, const WorkspaceSnapshot& snapshot,
                       CivilDate today) {
    if (!is_valid_uuid(id) || task.title.empty() || task.body.size() < 30) return false;
    if (YAML::Load(task.reminders_yaml).size() != 0) return false;
    if (!task.parent_id.empty() && !snapshot.tasks.contains(task.parent_id)) return false;
    if (!task_assets_valid(task)) return false;
    if (YAML::Load(task.recurrence_yaml).IsMap()) {
        const auto due = CivilDate::parse_iso_date(task.due_yaml);
        if (!due.valid() || due <= today) return false;
    }
    return true;
}

bool valid_sample_tasks(const WorkspaceSnapshot& snapshot) {
    const auto today = CivilDate::current_local_date();
    for (const auto& [id, task] : snapshot.tasks) {
        if (!sample_task_valid(id, task, snapshot, today)) return false;
    }
    return true;
}

bool no_staging_directories(const std::filesystem::path& parent) {
    if (!std::filesystem::exists(parent)) return true;
    for (const auto& entry : std::filesystem::directory_iterator(parent)) {
        if (entry.path().filename().string().starts_with(".todobench-new-")) return false;
    }
    return true;
}

bool sample_branding_is_valid(const nuski::core::JsonValue::Object& sample) {
    if (json_string(sample, "name").find("CYBER BRAND") != std::string::npos) return false;
    if (json_string(sample, "description").find("CYBER BRAND") != std::string::npos) return false;
    const auto id = json_string(sample, "id");
    const bool web = id == "moving" || id == "client" || id == "launch";
    int mentions = 0;
    for (const auto& value : json_array(sample, "tasks")) {
        const auto* task = value.getIf<nuski::core::JsonValue::Object>();
        if (!task) continue;
        if (json_string(*task, "title").find("CYBER BRAND") != std::string::npos) return false;
        const auto body = json_string(*task, "body");
        if (body.starts_with("# CYBER BRAND")) return false;
        mentions += count_occurrences(body, "CYBER BRAND");
    }
    return mentions == (web ? 1 : 0);
}

void verify_workflow_creation(const std::string& workflow, std::size_t count) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path() / "chosen";
    WorkspaceRecipe recipe{"Practice", workflow, "light", "total_commander"};
    const auto created = create_sample_workspace(root, recipe);
    TB_COMPARE(created.status, SaveStatus::Saved);
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.tasks.size(), count);
    TB_VERIFY(snapshot.diagnostics.empty());
    TB_VERIFY(valid_sample_tasks(snapshot));
    const auto loaded = load_settings(root / "settings.json");
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& settings = std::get<Settings>(loaded);
    TB_COMPARE(settings.theme, "light");
    TB_COMPARE(settings.keyboard_preset, "total_commander");
    TB_VERIFY(usable_views(settings, snapshot));
}

void verify_rejects_nonempty(const std::string& workflow) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    std::ofstream(root / "keep.txt") << "Keep my existing work";
    TB_COMPARE(create_sample_workspace(root, {"Practice", workflow}).status, SaveStatus::Error);
    std::ifstream file(root / "keep.txt");
    const std::string contents{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    TB_COMPARE(contents, "Keep my existing work");
    TB_VERIFY(!std::filesystem::exists(root / "settings.json"));
}

void verify_equivalent_destination(const std::string& workflow, bool existing, std::string_view suffix,
                                   std::size_t task_count) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    const auto target = parent / "workspace";
    if (existing) TB_VERIFY(std::filesystem::create_directory(target));
    const auto destination = std::filesystem::path(target.string() + std::string(suffix));
    const auto result = create_sample_workspace(destination, {"Equivalent", workflow});
    TB_COMPARE(result.status, SaveStatus::Saved);
    const auto snapshot = WorkspaceScanner{}.scan(target);
    TB_COMPARE(snapshot.tasks.size(), task_count);
    TB_VERIFY(snapshot.diagnostics.empty());
    TB_VERIFY(std::filesystem::exists(target / "settings.json"));
    TB_VERIFY(no_staging_directories(parent));
    TB_VERIFY(no_staging_directories(target));
}
}  // namespace

TB_TEST(createsEachWorkflow) {
    TB_VERIFY(!sample_workflows().empty());
    for (const auto& value : sample_workflows()) {
        const auto* sample = value.getIf<nuski::core::JsonValue::Object>();
        TB_VERIFY(sample != nullptr);
        const auto id = json_string(*sample, "id");
        TB_VERIFY(sample_branding_is_valid(*sample));
        const std::size_t count = id == "tutorial" ? 13U : json_array(*sample, "tasks").size();
        verify_workflow_creation(id, count);
    }
}

TB_TEST(rejectsNonemptyFolder) {
    TB_VERIFY(!sample_workflows().empty());
    for (const auto& value : sample_workflows()) {
        const auto* sample = value.getIf<nuski::core::JsonValue::Object>();
        TB_VERIFY(sample != nullptr);
        verify_rejects_nonempty(json_string(*sample, "id"));
    }
}

TB_TEST(unknownWorkflowLeavesNoFiles) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    TB_COMPARE(create_sample_workspace(parent / "bad", {"Practice", "unknown"}).status, SaveStatus::Error);
    TB_VERIFY(std::filesystem::is_empty(parent));
}

TB_TEST(advancedSampleRoundTripsArchive) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    TB_COMPARE(create_sample_workspace(parent / "original", {"Practice", "client"}).status, SaveStatus::Saved);
    TB_VERIFY(WorkspaceArchive::export_workspace(parent / "original", parent / "backup.7z").success);
    TB_VERIFY(WorkspaceArchive::import_workspace(parent / "backup.7z", parent / "restored").success);
    const auto original = WorkspaceScanner{}.scan(parent / "original");
    const auto restored = WorkspaceScanner{}.scan(parent / "restored");
    TB_COMPARE(original.tasks.size(), restored.tasks.size());
    for (const auto& [id, task] : original.tasks) TB_COMPARE(restored.tasks.at(id).body, task.body);
    TB_VERIFY(restored.diagnostics.empty());
}

TB_TEST(repeatedSamplesHaveIndependentIds) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto parent = temporary.path();
    TB_COMPARE(create_sample_workspace(parent / "one", {"One", "moving"}).status, SaveStatus::Saved);
    TB_COMPARE(create_sample_workspace(parent / "two", {"Two", "moving"}).status, SaveStatus::Saved);
    const auto one = WorkspaceScanner{}.scan(parent / "one");
    const auto two = WorkspaceScanner{}.scan(parent / "two");
    for (const auto& entry : one.tasks) TB_VERIFY(!two.tasks.contains(entry.first));
}

TB_TEST(createsAtEquivalentEmptyDestinations) {
    for (const std::string_view workflow : {"blank", "simple"}) {
        const std::size_t count = workflow == "blank" ? 0U : 7U;
        for (const bool existing : {false, true}) {
            for (const std::string_view suffix : {"/", "/."}) {
                verify_equivalent_destination(std::string(workflow), existing, suffix, count);
            }
        }
    }
}

TB_TEST_MAIN()
