// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/front_matter_codec.h"
#include "storage/settings_codec.h"
#include "storage/workspace_store.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_archive.h"
#include "storage/archive_safety.h"
#include "storage/trash_store.h"
#include "app/markdown_editor.h"
#include "app/icons.h"
#include "tb_test.h"
#include <nuski/core/json.h>
#include <algorithm>
#include <fstream>
using Json = nuski::core::JsonValue;
namespace {
const Json::Object& object_of(const Json& value) {
    auto* result = value.getIf<Json::Object>();
    TB_VERIFY(result);
    return *result;
}
void check_extension(const Json::Object& object) {
    auto* views = object.at("saved_views").getIf<Json::Array>();
    TB_VERIFY(views);
    TB_COMPARE(object_of(object_of(views->at(0)).at("x")).at("keep"), Json(true));
}
} // namespace
using namespace todobench;
namespace {
std::string read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}
} // namespace
TB_TEST(malformedMetadata) {
    for (const auto& value :
         {"kind: task\norder: [bad]", "kind: task\ntitle: one\ntitle: two",
          "kind: task\nx: {nested: 1, nested: 2}", "kind: task\nschema_version: 0",
          "kind: task\nschema_version: text", "kind: task\ndue: {date: 2026-01-01}",
          "kind: task\nrecurrence: {interval: nope}", "kind: task\nreminders: [{minutes_before: -1}]",
          "kind: task\ntags: nope", "[one, two]", "kind: task\nx: &x {loop: *x}"}) {
        auto result = parse_task_markdown("task.md", std::string("---\n") + value + "\n---\nbody");
        TB_VERIFY2(std::holds_alternative<CodecError>(result), value);
    }
}
TB_TEST(delimitersAndBody) {
    TB_VERIFY(
        std::holds_alternative<CodecError>(parse_task_markdown("task.md", "---\nkind: task\n---oops\n")));
    const auto source =
        std::string("\xef\xbb\xbf---\r\nkind: task\r\ndue: '2026-09-07'\r\n---\r\n\r\nbody  \r\n");
    auto result = parse_task_markdown("task.md", source);
    TB_VERIFY(std::holds_alternative<TaskRecord>(result));
    auto task = std::get<TaskRecord>(result);
    TB_COMPARE(task.due_yaml, std::string("2026-09-07"));
    TB_COMPARE(task.body, std::string("\r\nbody  \r\n"));
    task.title = "edited";
    TB_COMPARE(std::get<TaskRecord>(parse_task_markdown("task.md", serialize_task_markdown(task))).body,
               task.body);
    MarkdownEditor editor;
    editor.set_markdown(task.body);
    TB_COMPARE(editor.markdown(), task.body);
    TB_VERIFY(!editor.is_dirty());
}
TB_TEST(projectNotesAndStaleSaves) {
    tb::test::TempDir temp;
    const auto root = temp.path();
    const auto path = root / "project.md";
    write(path, "---\r\nkind: project\r\nid: project\r\nx: {nested: [1, true]}\r\n---\r\nnotes  \r\n");
    auto project = std::get<ProjectRecord>(parse_project_markdown(path.string(), read(path)));
    project.display_name = "new name";
    WorkspaceStore store(root);
    TB_COMPARE(store.save_project(project).status, SaveStatus::Saved);
    TB_COMPARE(std::get<ProjectRecord>(parse_project_markdown(path.string(), read(path))).body, project.body);
    write(path, read(path) + "external\n");
    const auto external = read(path);
    TB_COMPARE(store.save_project(project).status, SaveStatus::Conflict);
    TB_COMPARE(read(path), external);
    TB_COMPARE(std::distance(std::filesystem::directory_iterator(root / ".todobench/conflicts"),
                             std::filesystem::directory_iterator()),
               2);
}
TB_TEST(settingsExtensionsAndStaleSaves) {
    tb::test::TempDir temp;
    const auto path = temp.path() / "settings.json";
    write(
        path,
        R"({"schema_version":1,"x":{"nested":[1,true]},"saved_views":[{"name":"one","sort":"manual","x":{"keep":true}}]})");
    auto settings = std::get<Settings>(load_settings(path));
    settings.saved_views[0].sort = TaskSort::Due;
    settings.workspace_name = "new name";
    std::string error;
    TB_VERIFY(save_settings(path, settings, error));
    auto object = object_of(Json::parse(read(path)).value());
    TB_VERIFY(object_of(object.at("x")).at("nested").getIf<Json::Array>());
    check_extension(object);
    TB_VERIFY(!settings_changed(settings));
    settings.theme = "dark";
    TB_VERIFY(save_settings(path, settings, error));
    write(path, read(path) + "\n");
    const auto external = read(path);
    settings.workspace_name = "local competitor";
    TB_VERIFY(!save_settings(path, settings, error));
    TB_COMPARE(read(path), external);
}
TB_TEST(renameViewRetainsExtensions) {
    tb::test::TempDir temp;
    const auto path = temp.path() / "settings.json";
    const std::string raw = "{ \"saved_views\": [{\"name\":\"old\",\"x\": {\"keep\":true}}] }\r\n";
    write(path, raw);
    auto settings = std::get<Settings>(load_settings(path));
    std::string error;
    TB_VERIFY(save_settings(path, settings, error));
    TB_COMPARE(read(path), raw);
    settings.saved_views[0].name = "renamed";
    TB_VERIFY(save_settings(path, settings, error));
    const auto object = object_of(Json::parse(read(path)).value());
    check_extension(object);
}
TB_TEST(invalidSettings) {
    for (const auto* json : {"{\"x\":1,\"x\":2}", "{\"x\":{\"a\":1,\"a\":2}}", "{\"schema_version\":2}",
                             "{\"schema_version\":\"1\"}", "{\"x\":"}) {
        tb::test::TempDir temp;
        const auto path = temp.path() / "settings.json";
        write(path, json);
        TB_VERIFY(std::holds_alternative<SettingsError>(load_settings(path)));
        std::string error;
        TB_VERIFY(!save_settings(path, Settings{}, error));
        TB_COMPARE(read(path), json);
    }
}
TB_TEST(portablePaths) {
    for (const auto* path : {"CON.txt", "file:stream", "dir/NUL", "a.", "a ", "a/../b", "a?b", "a\001b"})
        TB_VERIFY(!validate_archive_entry({path, ArchiveEntryType::RegularFile}).valid);
}
TB_TEST(archiveTruncationAndLocks) {
    tb::test::TempDir temp;
    const auto root = temp.path();
    TB_VERIFY(WorkspaceStore::create_workspace(root / "workspace", "Test").status == SaveStatus::Saved);
    write(root / "workspace/.todobench/workspace.lock", "transient");
    const auto archive = root / "export.7z";
    TB_VERIFY(WorkspaceArchive::export_workspace(root / "workspace", archive).success);
    TB_VERIFY(WorkspaceArchive::import_workspace(archive, root / "restored").success);
    TB_VERIFY(!std::filesystem::exists(root / "restored/.todobench/workspace.lock"));
    const auto bytes = read(archive);
    for (const auto removed : {1, 16, 64}) {
        write(root / "truncated.7z", bytes.substr(0, bytes.size() - removed));
        TB_VERIFY(!WorkspaceArchive::import_workspace(root / "truncated.7z", root / "bad").success);
        TB_VERIFY(!std::filesystem::exists(root / "bad"));
    }
}
TB_TEST(importedTrashRestoresInsideWorkspace) {
    tb::test::TempDir temp;
    const auto root = temp.path();
    const auto workspace = root / "original";
    TB_VERIFY(WorkspaceStore::create_workspace(workspace, "Test").status == SaveStatus::Saved);
    const auto project = WorkspaceScanner{}.scan(workspace).projects.begin()->second;
    TaskRecord task;
    task.id = "123e4567-e89b-42d3-a456-426614174001";
    task.source_path =
        (std::filesystem::path(project.source_path).parent_path() / "tasks/item/task.md").string();
    TB_VERIFY(WorkspaceStore(workspace).create_task(task).status == SaveStatus::Saved);
    const auto trashed = TrashStore(workspace).move_to_trash({task});
    TB_COMPARE(trashed.status, TrashStatus::Succeeded);
    TB_VERIFY(WorkspaceArchive::export_workspace(workspace, root / "snapshot.7z").success);
    TB_VERIFY(WorkspaceArchive::import_workspace(root / "snapshot.7z", root / "imported").success);
    const auto imported = root / "imported";
    const auto imported_project = WorkspaceScanner{}.scan(imported).projects.begin()->second;
    const auto fallback = std::filesystem::path(imported_project.source_path).parent_path() / "tasks";
    TB_COMPARE(TrashStore(imported).restore(trashed.id, fallback).status, TrashStatus::Succeeded);
    TB_VERIFY(!std::filesystem::exists(task.source_path));
    TB_COMPARE(WorkspaceScanner{}.scan(imported).tasks.size(), size_t(1));
}
TB_TEST(conflictingArchivePrefixes) {
    std::string error;
    TB_VERIFY(validate_archive_manifest(
                  {{"Dir/a", ArchiveEntryType::RegularFile}, {"dir/b", ArchiveEntryType::RegularFile}}, error)
                  .empty());
    TB_VERIFY(!error.empty());
    error.clear();
    TB_VERIFY(validate_archive_manifest(
                  {{"dir", ArchiveEntryType::RegularFile}, {"dir/b", ArchiveEntryType::RegularFile}}, error)
                  .empty());
    TB_VERIFY(!error.empty());
}
TB_TEST(iconsRender) {
    for (const auto* name :
         {"paperclip", "settings", "corner-down-right", "check", "arrow-right", "trash-2", "list-checks"}) {
        auto mask = lucide_mask(name, 20);
        TB_VERIFY2(std::ranges::any_of(mask.pixels, [](auto pixel) { return pixel != 0; }), name);
    }
    for (const auto size : {16u, 32u, 64u, 128u}) {
        const auto icon = launcher_icon_image(size);
        TB_COMPARE(icon.width, size);
        TB_COMPARE(icon.height, size);
        TB_COMPARE(icon.pixels.size(), size * size * 4u);
        TB_VERIFY(std::ranges::any_of(icon.pixels, [](auto byte) { return byte != 0; }));
    }
}
TB_TEST_MAIN()
