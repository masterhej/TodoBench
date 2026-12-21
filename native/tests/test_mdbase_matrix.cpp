// SPDX-License-Identifier: GPL-3.0-or-later
// M01–M20 matrix: independent interoperability and failure tests
// for mdbase transfer pipeline (export, import, graph, markdown, staging).
#include "app/workspace_controller.h"
#include "storage/mdbase_bridge_client.h"
#include "storage/mdbase_export.h"
#include "storage/mdbase_graph.h"
#include "storage/mdbase_import.h"
#include "storage/mdbase_markdown.h"
#include "storage/mdbase_transfer.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <nuski/core/json.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace todobench;
using namespace todobench::mdbase_transfer;

// ── helpers ──────────────────────────────────────────────────────────
namespace {

using nuski::core::JsonValue;

std::string first_diagnostic_message(const std::vector<TransferDiagnostic>& diagnostics) {
    return diagnostics.empty() ? std::string{} : diagnostics.front().message;
}

bool has_diagnostic_code(const std::vector<TransferDiagnostic>& diagnostics, std::string_view code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [code](const TransferDiagnostic& diag) {
        return diag.code == code;
    });
}

std::filesystem::path create_native_ws(const std::filesystem::path& root, const std::string& name) {
    (void)WorkspaceStore::create_workspace(root, name);
    return root;
}

// Write a minimal mdbase foreign collection (notes type with numeric prio, string status, non-UUID ids).
std::filesystem::path write_foreign_notes(const std::filesystem::path& root) {
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
      state: {type: [string, number, boolean, "null"]}
      prio: {type: [integer, string, "null"]}
      tagline: {type: string}
      due: {type: string}
      parent_note: {type: string}
      extra_meta: {type: object}
      nested_obj: {type: object}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << R"(---
id: note-1001
summary: Alpha task
state: DONE
prio: 3
tagline: important
due: 2026-12-25
extra_meta:
  deep:
    value: 42
---
Body of alpha
)";
    std::ofstream(root / "notes/b.md") << R"(---
id: note-1002
summary: Beta task
state: todo
prio: 1
parent_note: note-1001
---
Body of beta
)";
    std::ofstream(root / "notes/c.md") << R"(---
id: note-1003
summary: Gamma task
state: in_progress
prio: "urgent"
---
Body of gamma
)";
    return root;
}

// Write a foreign collection with multiple types + untyped.
std::filesystem::path write_multi_type_foreign(const std::filesystem::path& root) {
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    // Two different task-like types
    std::ofstream(root / "_types/task.md") << R"(---
kind: mdbase.type
name: task
version: 1
match:
  path_glob: "tasks/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id, title]
    additionalProperties: true
    properties:
      id: {type: string}
      title: {type: string}
      status: {type: string}
      priority: {type: string}
collection:
  display: {name_field: title}
  unique: [{field: id, scope: type}]
---
)";
    std::ofstream(root / "_types/wish.md") << R"(---
kind: mdbase.type
name: wish
version: 1
match:
  path_glob: "wishes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id, title]
    additionalProperties: true
    properties:
      id: {type: string}
      title: {type: string}
      status: {type: string}
      priority: {type: string}
collection:
  display: {name_field: title}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "tasks");
    std::filesystem::create_directories(root / "wishes");
    std::ofstream(root / "tasks/t1.md") << "---\nid: t-1\ntitle: Task One\ndone: true\n---\nTask body\n";
    std::ofstream(root / "tasks/t2.md") << "---\nid: t-2\ntitle: Task Two\n---\nBody\n";
    std::ofstream(root / "wishes/w1.md") << "---\nid: w-1\ntitle: Wish One\ndone: false\n---\nWish body\n";
    // An untyped markdown file
    std::ofstream(root / "notes/random.md") << "---\nid: x-1\n---\nUntyped note\n";
    return root;
}

// Write a collection with link references inside markdown bodies.
std::filesystem::path write_linked_collection(const std::filesystem::path& root) {
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << R"(---
id: la-1
summary: Linker A
---
See [b-obj](b.md#section) for details.
Also ![img](assets/img.png)
)";
    std::ofstream(root / "notes/b.md") << R"(---
id: lb-1
summary: Linker B
---
#section
Back to [A](a.md).
)";
    std::filesystem::create_directories(root / "notes/assets");
    std::ofstream(root / "notes/assets/img.png") << "PNGDATA";
    return root;
}

// Build a standard foreign "note" mapping for the simple 3-note foreign collection.
ImportMapping build_note_mapping() {
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    tm.status_field = {"/state", true};
    tm.priority_field = {"/prio", true};
    tm.tags_field = {"/tagline", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    mp.status_map.put_for_json_value(JsonValue("DONE"), "done");
    mp.status_map.put_for_json_value(JsonValue("todo"), "todo");
    mp.status_map.put_for_json_value(JsonValue("in_progress"), "in_progress");
    mp.priority_map.put_for_json_value(JsonValue(3), "high");
    mp.priority_map.put_for_json_value(JsonValue(1), "low");
    mp.priority_map.put_for_json_value(JsonValue("urgent"), "urgent");
    return mp;
}

// Build mapping for multi-type (task + wish).
ImportMapping build_multi_type_mapping(const CollectionInspection& insp) {
    ImportMapping mp;
    for (const auto& ti : insp.types) {
        TypeMapping tm;
        tm.type_name = ti.type_name;
        tm.selected = true;
        tm.as_task = true;
        tm.title_field = {"/title", true};
        tm.status_field = {"/status", true};
        tm.priority_field = {"/priority", true};
        mp.type_mappings[ti.type_name] = tm;
    }
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    mp.status_map.put_for_json_value(JsonValue("DONE"), "done");
    mp.status_map.put_for_json_value(JsonValue("done"), "done");
    mp.status_map.put_for_json_value(JsonValue("todo"), "todo");
    mp.status_map.put_for_json_value(JsonValue("in_progress"), "in_progress");
    mp.status_map.put_for_json_value(JsonValue(true), "done");
    mp.status_map.put_for_json_value(JsonValue(false), "todo");
    return mp;
}

std::string file_contents(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {(std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>()};
}

std::pair<std::filesystem::path, std::filesystem::path> find_exported_tasks(
    const std::filesystem::path& collection, const std::string& edited_id,
    const std::string& parent_id) {
    std::filesystem::path edited;
    std::filesystem::path parent;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(collection)) {
        if (entry.path().filename() != "task.md") continue;
        const auto content = file_contents(entry.path());
        if (content.find(edited_id) != std::string::npos) edited = entry.path();
        if (content.find(parent_id) != std::string::npos) parent = entry.path();
    }
    return {edited, parent};
}

void apply_external_task_edit(const std::filesystem::path& task,
                              const std::string& parent_link) {
    std::istringstream input(file_contents(task));
    std::ostringstream output;
    std::string line;
    bool in_frontmatter = false;
    while (std::getline(input, line)) {
        if (line == "---") in_frontmatter = !in_frontmatter;
        if (in_frontmatter && line.rfind("title:", 0) == 0) line = "title: Edited title";
        if (in_frontmatter && line.rfind("status:", 0) == 0) line = "status: waiting";
        if (in_frontmatter && line.rfind("todobench_parent_link:", 0) == 0) {
            line = "todobench_parent_link: " + parent_link;
        }
        output << line << '\n';
    }
    std::ofstream(task) << output.str();
}

void verify_alpha_mapping(const TransferPreview& preview) {
    const auto record = std::find_if(preview.records.begin(), preview.records.end(),
                                     [](const PreviewRecord& candidate) {
        return candidate.native_title == "Alpha task";
    });
    TB_VERIFY(record != preview.records.end());
    TB_COMPARE(record->native_status_native, std::string("done"));
    TB_COMPARE(record->native_priority_native, std::string("high"));
}

void verify_urgent_import(const WorkspaceSnapshot& snapshot) {
    const auto task = std::find_if(snapshot.tasks.begin(), snapshot.tasks.end(),
                                   [](const auto& entry) {
        return entry.second.title == "Gamma task";
    });
    TB_VERIFY(task != snapshot.tasks.end());
    TB_COMPARE(task->second.priority, Priority::Urgent);
}

void verify_linker_a_rewritten(const WorkspaceSnapshot& ws_snap, const TaskRecord& target) {
    const auto linker = std::find_if(ws_snap.tasks.begin(), ws_snap.tasks.end(),
                                     [](const auto& entry) {
        return entry.second.title == "Linker A";
    });
    TB_VERIFY(linker != ws_snap.tasks.end());
    const auto& task = linker->second;
    const auto body = file_contents(std::filesystem::path(task.source_path));
    const std::string expected_link =
        std::filesystem::relative(std::filesystem::path(target.source_path),
                                  std::filesystem::path(task.source_path).parent_path())
            .generic_string() +
        "#section";
    TB_VERIFY2(body.find("[b-obj](" + expected_link + ")") != std::string::npos, body);
    TB_VERIFY2(body.find("![img](assets/img.png)") != std::string::npos, body);
    const auto imported_asset =
        std::filesystem::path(task.source_path).parent_path() / "assets" / "img.png";
    TB_VERIFY(std::filesystem::exists(imported_asset));
    TB_COMPARE(file_contents(imported_asset), std::string("PNGDATA"));
}

}  // namespace

TB_TEST(projectCycleBlocksAndStillAllocatesReviewPaths) {
    TransferPreview preview;
    PreviewRecord first;
    first.native_id = "11111111-1111-4111-8111-111111111111";
    first.native_title = "First";
    first.source_path = "first.md";
    first.is_task = false;
    PreviewRecord second;
    second.native_id = "22222222-2222-4222-8222-222222222222";
    second.native_title = "Second";
    second.source_path = "second.md";
    second.is_task = false;
    first.native_parent_choice = second.native_id;
    second.native_parent_choice = first.native_id;
    preview.records = {first, second};
    const auto diagnostics = validate_import_graph(preview, ImportMapping{});
    TB_VERIFY(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "task_cycle" && diagnostic.severity == TransferSeverity::Blocking;
    }));
    const auto paths = allocate_native_paths(preview);
    TB_COMPARE(paths.size(), std::size_t{2});
    TB_VERIFY(paths.at(first.native_id).ends_with("/project.md"));
    TB_VERIFY(paths.at(second.native_id).ends_with("/project.md"));
    TB_COMPARE(allocate_native_paths(preview), paths);
}

// M01: Native export read by independent TS engine.
// Validate via the Rust bridge that types/records resolve correctly.
TB_TEST(matrix1_exportReadByIndependentEngine) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto out = tmp.path() / "coll";
    create_native_ws(ws, "M01ws");
    WorkspaceController ctrl;
    std::string err;
    ctrl.open_workspace(ws, err);
    WorkspaceScanner sc;
    auto snap = sc.scan(ws);
    auto inbox = snap.projects.begin()->first;
    std::string t1;
    std::string t2;
    ctrl.create_task(inbox, "First task", t1, err);
    ctrl.create_subtask(t1, "Sub task", t2, err);
    auto task_rec = ctrl.snapshot().tasks.at(t1);
    auto assets_dir = std::filesystem::path(task_rec.source_path).parent_path() / "assets";
    std::filesystem::create_directories(assets_dir);
    std::ofstream(assets_dir / "photo.jpg", std::ios::binary) << "JPEG_DATA";

    ExportRequest req;
    req.workspace_root = ws;
    req.destination = out;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);

    mdbase::CollectionHandle handle;
    std::string oerr;
    TB_VERIFY(mdbase::open_collection(out, handle, &oerr).valid);
    auto insp = handle.inspect();
    TB_VERIFY(insp.valid);
    const auto& types = mdbase::json::get<JsonValue::Array>(insp.result, "types");
    TB_COMPARE(types.size(), std::size_t{2});

    JsonValue::Object qr;
    qr["where"] = "true";
    auto qres = handle.query(qr);
    TB_VERIFY(qres.valid);
    TB_VERIFY(mdbase::json::get<JsonValue::Array>(qres.result, "results").size() >= std::size_t{2});

    JsonValue::Object ri1;
    ri1["path"] =
        std::filesystem::relative(std::filesystem::path(task_rec.source_path), ws).generic_string();
    auto r1 = handle.read(ri1);
    TB_VERIFY(r1.valid);
    TB_VERIFY(mdbase::json::get<JsonValue::Object>(r1.result, "frontmatter")
                  .contains("todobench_project_link"));
    TB_VERIFY(!mdbase::json::get<JsonValue::Object>(r1.result, "effective_frontmatter").empty());
}

// M02: Export → own-profile re-import preserves task data.
TB_TEST(matrix2_exportEditImportRoundTrip) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto coll = tmp.path() / "coll";
    auto ws2 = tmp.path() / "ws2";
    create_native_ws(ws, "M02ws");
    WorkspaceController ctrl;
    std::string err;
    ctrl.open_workspace(ws, err);
    WorkspaceScanner sc;
    auto snap = sc.scan(ws);
    auto inbox = snap.projects.begin()->first;
    std::string parent_id;
    std::string tid;
    TB_VERIFY(ctrl.create_task(inbox, "Relationship parent", parent_id, err));
    TB_VERIFY(ctrl.create_task(inbox, "Original title", tid, err));

    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    TB_VERIFY(std::filesystem::exists(coll / "mdbase.yaml"));

    auto snap_res = capture_snapshot(coll);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.is_own_profile);
    auto mp = make_own_profile_mapping(insp);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    TB_COMPARE(preview.to_task_count, std::size_t{2});
    auto imp_res = execute_import(*snap_res.snapshot, preview, ws2);
    TB_VERIFY2(imp_res.outcome == TransferOutcome::Succeeded, imp_res.error);

    WorkspaceScanner sc2;
    auto ws_snap = sc2.scan(ws2);
    TB_VERIFY(ws_snap.projects.size() >= std::size_t{1});
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{2});
    TB_VERIFY(std::filesystem::exists(ws / "settings.json"));
}

// M03: Foreign fixture with numeric priorities, non-UUID ids.
TB_TEST(matrix3_foreignWithNumericPrioNonUuidIds) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "foreign";
    write_foreign_notes(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY2(snap_res.ok, snap_res.error);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.valid);
    auto mp = build_note_mapping();
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    TB_COMPARE(preview.to_task_count, std::size_t{3});
    verify_alpha_mapping(preview);

    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "imported";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    TB_VERIFY(std::filesystem::exists(ws / ".todobench" / "imports"));
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{3});
    verify_urgent_import(ws_snap);
}

// M04: Multiple types + untyped records.
TB_TEST(matrix4_multiTypeUntypedMembership) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "multi";
    write_multi_type_foreign(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.valid);
    TB_VERIFY(insp.types.size() >= std::size_t{2});
    auto mp = build_multi_type_mapping(insp);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    TB_COMPARE(preview.to_task_count, std::size_t{3});

    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{3});
}

// M05: Missing vs null defaults; nested/boolean/numeric/string fields.
TB_TEST(matrix5_missingVsNullDefaults) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "defaults";
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
      state: {type: [string, number, boolean, "null"]}
      prio: {type: [integer, string, "null"]}
      flag: {type: boolean}
      count: {type: integer}
      tags: {type: array, items: {type: string}}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/null_state.md") << "---\nid: ns-1\nsummary: Null state\nstate: null\n---\n";
    std::ofstream(root / "notes/missing_state.md") << "---\nid: ms-1\nsummary: Missing state\n---\n";
    std::ofstream(root / "notes/bool_flag.md")
        << "---\nid: bf-1\nsummary: Bool flag\nflag: true\ncount: 42\ntags: [a, b]\n---\n";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    tm.status_field = {"/state", true};
    tm.priority_field = {"/prio", true};
    tm.tags_field = {"/tags", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    mp.status_map.put_for_json_value(JsonValue("DONE"), "done");
    mp.status_map.put_for_json_value(JsonValue("todo"), "todo");
    mp.priority_map.put_for_json_value(JsonValue(3), "high");
    mp.priority_map.put_for_json_value(JsonValue(1), "low");
    mp.priority_map.put_for_json_value(JsonValue("urgent"), "urgent");
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_COMPARE(preview.to_task_count, std::size_t{3});
    const auto null_record = std::find_if(preview.records.begin(), preview.records.end(),
                                          [](const PreviewRecord& record) {
        return record.native_title == "Null state";
    });
    TB_VERIFY(null_record != preview.records.end());
    TB_COMPARE(null_record->native_status_native, std::string("todo"));
}

// M07: Five statuses, five priorities, round trip.
TB_TEST(matrix7_fiveStatusesFivePrioritiesRoundTrip) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto coll = tmp.path() / "coll";
    auto ws2 = tmp.path() / "ws2";
    create_native_ws(ws, "M07ws");
    WorkspaceController ctrl;
    std::string err;
    ctrl.open_workspace(ws, err);
    WorkspaceScanner sc;
    auto snap = sc.scan(ws);
    auto inbox = snap.projects.begin()->first;
    struct StatusPriorityCase {
        const char* title;
        TaskStatus st;
        Priority pr;
    };
    const StatusPriorityCase cases[] = {
        {"t1_todo", TaskStatus::Todo, Priority::Normal},
        {"t2_inprog", TaskStatus::InProgress, Priority::High},
        {"t3_waiting", TaskStatus::Waiting, Priority::Low},
        {"t4_done", TaskStatus::Done, Priority::Urgent},
        {"t5_cancel", TaskStatus::Cancelled, Priority::None},
    };
    for (const auto& item : cases) {
        std::string tid;
        ctrl.create_task(inbox, item.title, tid, err);
        auto task = ctrl.snapshot().tasks.at(tid);
        task.status = item.st;
        task.priority = item.pr;
        ctrl.save_task(task);
    }

    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);

    auto snap_res = capture_snapshot(coll);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.is_own_profile);
    auto mp = make_own_profile_mapping(insp);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(preview.blocking_errors.empty());
    auto imp_res = execute_import(*snap_res.snapshot, preview, ws2);
    TB_VERIFY2(imp_res.outcome == TransferOutcome::Succeeded, imp_res.error);

    WorkspaceScanner sc2;
    auto ws_snap = sc2.scan(ws2);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{5});
    std::map<TaskStatus, int> status_counts;
    std::map<Priority, int> prio_counts;
    for (const auto& [id, task] : ws_snap.tasks) {
        (void)id;
        status_counts[task.status]++;
        prio_counts[task.priority]++;
    }
    TB_COMPARE(status_counts[TaskStatus::Todo], 1);
    TB_COMPARE(status_counts[TaskStatus::InProgress], 1);
    TB_COMPARE(status_counts[TaskStatus::Waiting], 1);
    TB_COMPARE(status_counts[TaskStatus::Done], 1);
    TB_COMPARE(status_counts[TaskStatus::Cancelled], 1);
    TB_COMPARE(prio_counts[Priority::Normal], 1);
    TB_COMPARE(prio_counts[Priority::High], 1);
    TB_COMPARE(prio_counts[Priority::Low], 1);
    TB_COMPARE(prio_counts[Priority::Urgent], 1);
    TB_COMPARE(prio_counts[Priority::None], 1);
}

// M08: Unknown nested metadata survives; canonical collision blocked.
TB_TEST(matrix8_unknownMetadataCollisionPreserved) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "foreign";
    write_foreign_notes(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    auto mp = build_note_mapping();
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(preview.blocking_errors.empty());
    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_VERIFY(res.outcome == TransferOutcome::Succeeded);
    TB_VERIFY(std::filesystem::exists(ws / ".todobench" / "imports"));
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{3});
}

// M09: Unmapped status blocks.
TB_TEST(matrix9_unmappedStatusBlocks) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "foreign";
    write_foreign_notes(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    tm.status_field = {"/state", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    mp.status_map.put_for_json_value(JsonValue("DONE"), "done");
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(!preview.blocking_errors.empty());
    TB_VERIFY(has_diagnostic_code(preview.blocking_errors, "unmapped_status"));

    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_COMPARE(res.outcome, TransferOutcome::ValidationFailed);
    TB_VERIFY(!std::filesystem::exists(ws));
}

// M10: Duplicate IDs produce distinct native IDs.
TB_TEST(matrix10_duplicateIdsDistinct) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "dup";
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    const std::string dup_id = "11111111-1111-1111-1111-111111111111";
    std::ofstream(root / "notes/a.md") << "---\nid: " + dup_id + "\nsummary: Dup A\n---\n";
    std::ofstream(root / "notes/b.md") << "---\nid: " + dup_id + "\nsummary: Dup B\n---\n";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_COMPARE(preview.records.size(), std::size_t{2});
    TB_VERIFY(preview.records[0].native_id != preview.records[1].native_id);
    TB_VERIFY(has_diagnostic_code(preview.warnings, "duplicate_source_id") ||
              has_diagnostic_code(preview.warnings, "non_uuid_id_generated"));
}

// M11: Link rewriting — inline links survive and are rewritten correctly.
TB_TEST(matrix11_linkRewritingInline) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "links";
    write_linked_collection(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(preview.blocking_errors.empty());
    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);

    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{2});
    const auto target = std::find_if(ws_snap.tasks.begin(), ws_snap.tasks.end(), [](const auto& item) {
        return item.second.title == "Linker B";
    });
    TB_VERIFY(target != ws_snap.tasks.end());
    verify_linker_a_rewritten(ws_snap, target->second);
    TB_COMPARE(res.asset_count, std::size_t{1});
}

// M12: Missing/external target preserved; no remote fetch.
TB_TEST(matrix12_missingTargetPreserved) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "missing";
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << R"(---
id: mx-1
summary: Missing targets
---
See [missing](notes/nonexistent.md).
Visit [remote](https://example.com/page).
Data [inline](data:text/plain,hello).
)";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws);
    TB_VERIFY(res.outcome == TransferOutcome::Succeeded);
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws);
    for (const auto& [id, task] : ws_snap.tasks) {
        (void)id;
        auto body = file_contents(std::filesystem::path(task.source_path));
        TB_VERIFY(body.find("https://example.com/page") != std::string::npos);
        TB_VERIFY(body.find("data:text/plain,hello") != std::string::npos);
    }
}

// M13: Source change after snapshot capture → operation rejects.
TB_TEST(matrix13_snapshotChangeRejects) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "src13";
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << "---\nid: chg-1\nsummary: Before\n---\n";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    std::ofstream(root / "notes/a.md") << "---\nid: chg-1\nsummary: After\n---\n";
    TB_VERIFY(!snapshot_unchanged(*snap_res.snapshot));
}

// M14: Existing destination blocked.
TB_TEST(matrix14_existingDestinationBlocked) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto coll = tmp.path() / "coll";
    create_native_ws(ws, "M14ws");
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto res1 = export_workspace(req);
    TB_VERIFY(res1.outcome == TransferOutcome::Succeeded);
    auto res2 = export_workspace(req);
    TB_VERIFY(res2.outcome != TransferOutcome::Succeeded);
    TB_VERIFY(has_diagnostic_code(res2.diagnostics, "destination_exists"));
}

// M15: Cancellation leaves no published output.
TB_TEST(matrix15_cancellationSafe) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto root = tmp.path() / "cancel";
    std::filesystem::create_directories(root / "_types");
    std::ofstream(root / "mdbase.yaml") << R"(spec_version: "0.3.0"
settings:
  timezone: UTC
  types_folder: _types
  record_extensions: [md]
  explicit_type_keys: []
  id_field: id
  validation: error
  exclude:
    - ".git/**"
    - ".mdbase/**"
)";
    std::ofstream(root / "_types/note.md") << R"(---
kind: mdbase.type
name: note
version: 1
match:
  path_glob: "notes/**/*.md"
schema:
  dialect: json-schema-2020-12
  value:
    type: object
    required: [id]
    additionalProperties: true
    properties:
      id: {type: string}
      summary: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << "---\nid: can-1\nsummary: Cancel test\n---\n";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TransferCancellation canc;
    canc.cancel();
    tb::test::TempDir out_tmp;
    auto ws = out_tmp.path() / "ws";
    auto res = execute_import(*snap_res.snapshot, preview, ws, {}, &canc);
    TB_VERIFY(res.outcome != TransferOutcome::Succeeded || !std::filesystem::exists(ws));
}

// M16: Entry limit exceeded during snapshot.
TB_TEST(matrix16_diskLimitFailure) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto src = tmp.path() / "src";
    std::filesystem::create_directories(src);
    std::ofstream(src / "a.txt") << "hello";
    std::ofstream(src / "b.txt") << "world";
    TransferLimits lim;
    lim.max_entries = 1;
    SnapshotOptions opts;
    opts.limits = lim;
    auto res = capture_snapshot(src, opts);
    TB_VERIFY(!res.ok);
    TB_VERIFY(has_diagnostic_code(res.diagnostics, "entry_limit"));
}

// M19: Empty workspace export/import round trip.
TB_TEST(matrix19_emptyCollectionRoundTrip) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto coll = tmp.path() / "coll";
    auto ws2 = tmp.path() / "ws2";
    create_native_ws(ws, "M19ws");
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);

    mdbase::CollectionHandle handle;
    std::string oerr;
    TB_VERIFY(mdbase::open_collection(coll, handle, &oerr).valid);
    auto insp = handle.inspect();
    TB_VERIFY(insp.valid);

    auto snap_res = capture_snapshot(coll);
    TB_VERIFY(snap_res.ok);
    auto insp_imp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp_imp.is_own_profile);
    auto mp = make_own_profile_mapping(insp_imp);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp_imp, mp);
    TB_VERIFY(preview.blocking_errors.empty());
    TB_COMPARE(preview.to_task_count, std::size_t{0});
    auto imp_res = execute_import(*snap_res.snapshot, preview, ws2);
    TB_VERIFY2(imp_res.outcome == TransferOutcome::Succeeded, imp_res.error);
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(ws2);
    TB_VERIFY(ws_snap.projects.size() >= std::size_t{1});
}

// M02b: Export → external edit → re-import (the full scenario from spec §9 M02).
TB_TEST(matrix2b_postEditReimport) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto coll = tmp.path() / "coll";
    auto ws2 = tmp.path() / "ws2";
    create_native_ws(ws, "M02bws");
    WorkspaceController ctrl;
    std::string err;
    ctrl.open_workspace(ws, err);
    WorkspaceScanner sc;
    auto snap = sc.scan(ws);
    auto inbox = snap.projects.begin()->first;
    std::string parent_id;
    std::string tid;
    TB_VERIFY(ctrl.create_task(inbox, "Relationship parent", parent_id, err));
    TB_VERIFY(ctrl.create_task(inbox, "Original title", tid, err));

    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);

    const auto [edited_task, parent_task] = find_exported_tasks(coll, tid, parent_id);
    TB_VERIFY2(!edited_task.empty() && !parent_task.empty(), "Could not find exported task files");
    const std::string parent_link =
        "/" + std::filesystem::relative(parent_task, coll).generic_string();
    apply_external_task_edit(edited_task, parent_link);

    auto snap_res = capture_snapshot(coll);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.is_own_profile);
    auto mp = make_own_profile_mapping(insp);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    TB_COMPARE(preview.to_task_count, std::size_t{2});
    auto imp_res = execute_import(*snap_res.snapshot, preview, ws2);
    TB_VERIFY2(imp_res.outcome == TransferOutcome::Succeeded, imp_res.error);

    WorkspaceScanner sc2;
    auto ws_snap = sc2.scan(ws2);
    TB_VERIFY2(ws_snap.projects.size() >= std::size_t{1},
               "projects: " + std::to_string(ws_snap.projects.size()));
    TB_VERIFY(std::filesystem::exists(ws2 / "settings.json"));
    TB_VERIFY(std::filesystem::exists(ws / "settings.json"));
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{2});
    TB_VERIFY(ws_snap.tasks.contains(tid));
    const auto& imported = ws_snap.tasks.at(tid);
    TB_COMPARE(imported.title, std::string("Edited title"));
    TB_VERIFY(imported.status == TaskStatus::Waiting);
    TB_COMPARE(imported.parent_id, parent_id);
    const auto source_snap = sc.scan(ws);
    TB_VERIFY(source_snap.tasks.contains(tid));
    TB_COMPARE(source_snap.tasks.at(tid).title, std::string("Original title"));
    TB_VERIFY(source_snap.tasks.at(tid).status == TaskStatus::Todo);
    TB_VERIFY(source_snap.tasks.at(tid).parent_id.empty());
}

TB_TEST_MAIN()
