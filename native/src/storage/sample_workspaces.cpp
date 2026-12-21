// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/sample_workspaces.h"

#include "domain/time_types.h"
#include "domain/timezone.h"
#include "storage/attachment_store.h"
#include "storage/directory_names.h"
#include "storage/settings_codec.h"
#include "storage/todobench_embedded_workflows.h"
#include "storage/workspace_creation.h"
#include "storage/workspace_scanner.h"

#include <nuski/core/crypto.h>

#include <cstdint>
#include <stdexcept>
#include <unordered_map>

namespace todobench {
namespace {

using JsonArray = nuski::core::JsonValue::Array;
using JsonObject = nuski::core::JsonValue::Object;

const nuski::core::JsonValue* find_field(const JsonObject& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

std::string text(const JsonObject& object, const char* key) {
    const auto* value = find_field(object, key);
    if (!value) return {};
    const auto* str = value->getIf<std::string>();
    return str ? *str : std::string{};
}

int integer(const JsonObject& object, const char* key, int fallback = 0) {
    const auto* value = find_field(object, key);
    if (!value) return fallback;
    if (const auto* number = value->getIf<std::int64_t>()) return static_cast<int>(*number);
    if (const auto* number = value->getIf<double>()) return static_cast<int>(*number);
    return fallback;
}

bool flag(const JsonObject& object, const char* key, bool fallback = false) {
    const auto* value = find_field(object, key);
    if (!value) return fallback;
    const auto* boolean = value->getIf<bool>();
    return boolean ? *boolean : fallback;
}

const JsonArray& array_field(const JsonObject& object, const char* key) {
    static const JsonArray empty;
    const auto* value = find_field(object, key);
    if (!value) return empty;
    const auto* array = value->getIf<JsonArray>();
    return array ? *array : empty;
}

std::string new_id() { return nuski::core::uuidV4(); }

void require_saved(const SaveResult& result) {
    if (result.status != SaveStatus::Saved) throw std::runtime_error(result.message);
}

JsonArray read_catalog() {
    nuski::core::ParseError error;
    const auto parsed = nuski::core::JsonValue::parse(::embedded_workflows_json(), &error);
    if (!parsed) throw std::runtime_error("Cannot read sample workflows: " + error.message);
    const auto* catalog = parsed->getIf<JsonArray>();
    if (!catalog) throw std::runtime_error("Invalid sample workflow catalog");
    return *catalog;
}

using ProjectMap = std::unordered_map<std::string, ProjectRecord>;

ProjectMap create_projects(const std::filesystem::path& root, const JsonObject& workflow) {
    const auto snapshot = WorkspaceScanner{}.scan(root);
    ProjectMap projects{{"inbox", snapshot.projects.begin()->second}};
    WorkspaceStore store(root);
    for (const auto& value : array_field(workflow, "projects")) {
        const auto* source = value.getIf<JsonObject>();
        if (!source) continue;
        const auto parent = text(*source, "parent");
        ProjectRecord project;
        project.id = new_id();
        project.display_name = text(*source, "name");
        auto directory = root;
        if (!parent.empty()) {
            project.parent_id = projects.at(parent).id;
            directory = std::filesystem::path(projects.at(parent).source_path).parent_path();
        }
        project.source_path =
            (allocate_directory(directory / "projects", project.display_name, "project") / "project.md").string();
        require_saved(store.save_project(project));
        projects.emplace(text(*source, "key"), std::move(project));
    }
    return projects;
}

void apply_sample_metadata(TaskRecord& task, const JsonObject& source) {
    for (const auto& tag : array_field(source, "tags")) {
        if (const auto* tag_text = tag.getIf<std::string>()) task.tags.push_back(*tag_text);
    }
    if (source.contains("status") && !parse_task_status(text(source, "status"), task.status)) {
        throw std::runtime_error("Invalid sample status");
    }
    if (source.contains("priority") && !parse_priority(text(source, "priority"), task.priority)) {
        throw std::runtime_error("Invalid sample priority");
    }
    if (source.contains("due")) {
        task.due_yaml = CivilDate::current_local_date().add_days(integer(source, "due")).format_iso_date();
    }
    if (flag(source, "weekly")) {
        task.recurrence_yaml =
            "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\nreset_checklist: true\n";
    }
    if (task.status == TaskStatus::Done) task.completed_at = task.updated_at;
    if (task.status == TaskStatus::Waiting) task.previous_open_status = task.status;
}

void attach_brief(TaskRecord& task, const JsonObject& source) {
    if (!source.contains("attachment")) return;
    const auto attachment = AttachmentStore::import_bytes(
        std::filesystem::path(task.source_path).parent_path(), text(source, "attachment"), ".txt");
    if (!attachment.success) throw std::runtime_error(attachment.error);
    task.body += "\n\n[Open the project brief](" + attachment.relative_link + ")\n";
}

std::string create_tasks(const std::filesystem::path& root, const JsonObject& workflow,
                         const ProjectMap& projects) {
    WorkspaceStore store(root);
    std::unordered_map<std::string, std::string> ids;
    std::string first;
    int order = 0;
    for (const auto& value : array_field(workflow, "tasks")) {
        const auto* source = value.getIf<JsonObject>();
        if (!source) continue;
        const auto& project = projects.at(text(*source, "project"));
        TaskRecord task;
        task.id = new_id();
        task.project_id = project.id;
        task.title = text(*source, "title");
        task.body = text(*source, "body");
        task.order = ++order * 1024;
        task.created_at = InstantMs::now_utc().format_iso_utc_ms();
        task.updated_at = task.created_at;
        task.revision = new_id();
        if (source->contains("parent")) task.parent_id = ids.at(text(*source, "parent"));
        task.source_path =
            (allocate_directory(std::filesystem::path(project.source_path).parent_path() / "tasks",
                                task.title, "task") /
             "task.md")
                .string();
        apply_sample_metadata(task, *source);
        attach_brief(task, *source);
        require_saved(store.create_task(task));
        ids.emplace(text(*source, "key"), task.id);
        if (first.empty()) first = task.id;
    }
    return first;
}

void configure_views(Settings& settings, const JsonObject& workflow, const ProjectMap& projects,
                     const std::string& first) {
    settings.open_view_tabs = {{"All Tasks", {}, TaskSort::Manual, first, 0, true}};
    const auto active = text(workflow, "active");
    for (const auto& [key, project] : projects) {
        if (key != active && key != "inbox") continue;
        settings.open_view_tabs.push_back(
            {project.display_name, "project:" + project.id, TaskSort::Manual,
             key == active ? first : "", 0, false});
        if (key == active) {
            settings.active_view_tab = static_cast<int>(settings.open_view_tabs.size()) - 1;
        }
    }
    for (const auto& value : array_field(workflow, "views")) {
        const auto* view = value.getIf<JsonObject>();
        if (!view) continue;
        settings.saved_views.push_back(
            {text(*view, "name"), text(*view, "expression"), TaskSort::Manual});
    }
    settings.tag_colors = {{"client", "#bbdefb"}, {"qa", "#c8e6c9"}, {"blocker", "#ffcdd2"},
                           {"assets", "#b2dfdb"}, {"review", "#d1c4e9"}, {"search", "#ffe0b2"},
                           {"waiting", "#fff9c4"}};
}

void populate(const std::filesystem::path& root, const WorkspaceRecipe& recipe) {
    const auto workflow = sample_workflow(recipe.workflow);
    require_saved(WorkspaceStore::create_workspace(root, recipe.name, recipe.workflow == "tutorial"));
    const auto loaded = load_settings(root / "settings.json");
    if (!std::holds_alternative<Settings>(loaded)) {
        throw std::runtime_error("Cannot load new workspace settings");
    }
    auto settings = std::get<Settings>(loaded);
    if (recipe.workflow != "tutorial" && recipe.workflow != "blank") {
        const auto projects = create_projects(root, workflow);
        const auto first = create_tasks(root, workflow, projects);
        configure_views(settings, workflow, projects, first);
    }
    settings.theme = recipe.theme;
    settings.keyboard_preset = recipe.keyboard;
    settings.timezone = system_iana_timezone_id();
    settings.formatting_rules = default_formatting_rules();
    std::string error;
    if (!save_settings(root / "settings.json", settings, error)) throw std::runtime_error(error);
}

}  // namespace

const nuski::core::JsonValue::Array& sample_workflows() {
    static const auto catalog = read_catalog();
    return catalog;
}

nuski::core::JsonValue::Object sample_workflow(const std::string& id) {
    for (const auto& value : sample_workflows()) {
        const auto* object = value.getIf<JsonObject>();
        if (object && text(*object, "id") == id) return *object;
    }
    throw std::runtime_error("Unknown sample workflow: " + id);
}

SaveResult create_sample_workspace(const std::filesystem::path& root, const WorkspaceRecipe& recipe) {
    return create_staged_workspace(
        root, [&recipe](const std::filesystem::path& staging) { populate(staging, recipe); });
}

}  // namespace todobench
