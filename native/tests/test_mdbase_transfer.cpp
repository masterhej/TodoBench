// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <nuski/core/url.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <latch>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace todobench;
using namespace todobench::mdbase_transfer;

namespace {

using nuski::core::JsonValue;

std::string read_binary_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string first_diagnostic_message(const std::vector<TransferDiagnostic>& diagnostics) {
    return diagnostics.empty() ? std::string{} : diagnostics.front().message;
}

bool has_diagnostic_code(const std::vector<TransferDiagnostic>& diagnostics, std::string_view code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [code](const TransferDiagnostic& diag) {
        return diag.code == code;
    });
}

std::string format_diagnostics(const std::vector<TransferDiagnostic>& diagnostics) {
    std::string out;
    for (const auto& diag : diagnostics) {
        if (!out.empty()) out += "; ";
        out += diag.code + ": " + diag.message;
    }
    return out;
}

std::filesystem::path write_foreign_collection(const std::filesystem::path& root) {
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
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/a.md") << R"(---
id: fk-1
summary: Foreign note A
state: DONE
prio: 3
tagline: alpha
---
Body A
)";
    std::ofstream(root / "notes/b.md") << R"(---
id: fk-2
summary: Foreign note B
state: todo
prio: 1
---
Body B
)";
    return root;
}

struct DatetimeVariantCase {
    std::string id;
    std::string filename;
    std::string datetime_value;
    std::string expected_due_date;
    std::string expected_created_iso;
};

void write_datetime_variants_collection(const std::filesystem::path& root,
                                        const std::vector<DatetimeVariantCase>& cases) {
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
      due: {type: string}
      created: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    for (const auto& item : cases) {
        std::ofstream(root / "notes" / item.filename)
            << "---\nid: " << item.id
            << "\nsummary: " << item.id
            << "\ndue: \"" << item.datetime_value << "\""
            << "\ncreated: \"" << item.datetime_value << "\""
            << "\n---\nBody\n";
    }
}

void verify_all_tasks(const TransferPreview& preview) {
    for (const auto& record : preview.records) TB_VERIFY(record.is_task);
}

std::string first_scan_error(const WorkspaceSnapshot& snapshot) {
    const auto error = std::find_if(snapshot.diagnostics.begin(), snapshot.diagnostics.end(),
                                    [](const Diagnostic& diagnostic) {
        return diagnostic.severity == Diagnostic::Severity::Error;
    });
    return error == snapshot.diagnostics.end() ? std::string{} : error->message;
}

void verify_foreign_alpha(const WorkspaceSnapshot& snapshot) {
    const auto task = std::find_if(snapshot.tasks.begin(), snapshot.tasks.end(),
                                   [](const auto& entry) {
        return entry.second.title == "Foreign note A";
    });
    TB_VERIFY(task != snapshot.tasks.end());
    TB_COMPARE(task->second.priority, Priority::High);
    TB_VERIFY(std::find(task->second.tags.begin(), task->second.tags.end(), "alpha") !=
              task->second.tags.end());
}

}  // namespace

TB_TEST(foreignImportMapsCorrectly) {
    tb::test::TempDir coll_root;
    TB_VERIFY(coll_root.is_valid());
    auto root = coll_root.path() / "foreign";
    write_foreign_collection(root);
    auto snap_res = capture_snapshot(root);
    TB_VERIFY2(snap_res.ok, snap_res.error);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.valid);
    TB_VERIFY(!insp.all_record_paths.empty());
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
    mp.priority_map.put_for_json_value(JsonValue(3), "high");
    mp.priority_map.put_for_json_value(JsonValue(1), "low");
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    TB_COMPARE(preview.to_task_count, std::size_t{2});
    TB_COMPARE(preview.to_project_count, std::size_t{0});
    verify_all_tasks(preview);

    tb::test::TempDir out_tmp;
    auto dest_ws = out_tmp.path() / "imported_ws";
    auto res = execute_import(*snap_res.snapshot, preview, dest_ws);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    WorkspaceScanner sc;
    auto ws_snap = sc.scan(dest_ws);
    const std::string scan_error = first_scan_error(ws_snap);
    TB_VERIFY2(scan_error.empty(), scan_error);
    TB_COMPARE(ws_snap.tasks.size(), std::size_t{2});
    TB_VERIFY(std::filesystem::exists(dest_ws / ".todobench" / "imports"));
    verify_foreign_alpha(ws_snap);
}

TB_TEST(unmappedStatusBlocks) {
    tb::test::TempDir coll_root;
    TB_VERIFY(coll_root.is_valid());
    auto root = coll_root.path() / "foreign2";
    write_foreign_collection(root);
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
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    mp.status_map.put_for_json_value(JsonValue("DONE"), "done");
    mp.priority_map.put_for_json_value(JsonValue(3), "high");
    mp.priority_map.put_for_json_value(JsonValue(1), "low");
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(!preview.blocking_errors.empty());
    TB_VERIFY(has_diagnostic_code(preview.blocking_errors, "unmapped_status"));

    tb::test::TempDir out_tmp;
    auto dest_ws = out_tmp.path() / "ws_blocked";
    auto res = execute_import(*snap_res.snapshot, preview, dest_ws);
    TB_COMPARE(res.outcome, TransferOutcome::ValidationFailed);
    TB_VERIFY(!std::filesystem::exists(dest_ws));
}

TB_TEST(duplicateIdsWarnAndDistinct) {
    tb::test::TempDir coll_root;
    TB_VERIFY(coll_root.is_valid());
    auto root = coll_root.path() / "dup";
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
    std::ofstream(root / "notes/a.md") << "---\nid: " + dup_id + "\nsummary: A\n---\nA\n";
    std::ofstream(root / "notes/b.md") << "---\nid: " + dup_id + "\nsummary: B\n---\nB\n";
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
    const bool has_dup_warn = has_diagnostic_code(preview.warnings, "duplicate_source_id") ||
                              has_diagnostic_code(preview.warnings, "non_uuid_id_generated");
    TB_VERIFY2(has_dup_warn, format_diagnostics(preview.warnings));
    tb::test::TempDir out_tmp;
    auto dest_ws = out_tmp.path() / "ws_dup";
    auto res = execute_import(*snap_res.snapshot, preview, dest_ws);
    TB_VERIFY(res.outcome == TransferOutcome::Succeeded);
    WorkspaceScanner sc;
    auto snap = sc.scan(dest_ws);
    TB_COMPARE(snap.tasks.size(), std::size_t{2});
}

TB_TEST(emptyWorkspaceRoundTrip) {
    tb::test::TempDir ws_tmp;
    TB_VERIFY(ws_tmp.is_valid());
    auto ws = ws_tmp.path() / "ws";
    auto coll = ws_tmp.path() / "coll";
    TB_VERIFY(WorkspaceStore::create_workspace(ws, "EmptyRT").status == SaveStatus::Saved);
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = coll;
    auto exp = export_workspace(req);
    TB_VERIFY2(exp.outcome == TransferOutcome::Succeeded, exp.error);

    auto snap_res = capture_snapshot(coll);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.is_own_profile);
    auto mp = make_own_profile_mapping(insp);
    TB_VERIFY(mp.find_type("__untyped__") != nullptr);
    TB_VERIFY(mp.find_type("__untyped__")->as_task);
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY2(preview.blocking_errors.empty(), first_diagnostic_message(preview.blocking_errors));
    tb::test::TempDir out_tmp2;
    auto ws2 = out_tmp2.path() / "ws2";
    auto res = execute_import(*snap_res.snapshot, preview, ws2);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    WorkspaceScanner sc;
    auto s = sc.scan(ws2);
    TB_VERIFY(s.projects.size() >= std::size_t{1});
    TB_VERIFY(s.diagnostics.empty());
}

TB_TEST(graphCrossProjectBlocked) {
    tb::test::TempDir coll_root;
    TB_VERIFY(coll_root.is_valid());
    auto root = coll_root.path() / "graph";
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
      project: {type: string}
      parent: {type: string}
collection:
  display: {name_field: summary}
  unique: [{field: id, scope: type}]
---
)";
    std::filesystem::create_directories(root / "notes");
    std::ofstream(root / "notes/p1.md") << "---\nid: p1\nsummary: Task p1\nproject: projA\n---\nA\n";
    std::ofstream(root / "notes/p2.md") << "---\nid: p2\nsummary: Task p2\nproject: projB\nparent: p1\n---\nB\n";
    auto snap_res = capture_snapshot(root);
    TB_VERIFY(snap_res.ok);
    auto insp = inspect_import_source(*snap_res.snapshot);
    ImportMapping mp;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    tm.project_mode = "string_label";
    tm.project_field = {"/project", true};
    tm.parent_mode = "id_ref";
    tm.parent_field = {"/parent", true};
    mp.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mp.type_mappings["__untyped__"] = um;
    auto preview = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(has_diagnostic_code(preview.blocking_errors, "cross_project_parent"));

    const auto first = std::ranges::find_if(preview.records, [](const PreviewRecord& record) {
        return record.source_path == "notes/p1.md";
    });
    TB_VERIFY(first != preview.records.end());
    mp.record_project_overrides["notes/p2.md"] = first->native_project_choice;
    const auto repaired = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(!has_diagnostic_code(repaired.blocking_errors, "cross_project_parent"));
}

TB_TEST(titleMissingRequiresAck) {
    tb::test::TempDir coll_root;
    TB_VERIFY(coll_root.is_valid());
    auto root = coll_root.path() / "titlemiss";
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
    std::ofstream(root / "notes/a.md") << "---\nid: a1\n---\nNo summary\n";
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
    TB_VERIFY(has_diagnostic_code(preview.blocking_errors, "title_missing_requires_ack"));
    mp.accept_empty_title_as_filename_stem = true;
    auto preview2 = build_transfer_preview(*snap_res.snapshot, insp, mp);
    TB_VERIFY(preview2.blocking_errors.empty());
    const bool has_fallback = std::any_of(preview2.records.begin(), preview2.records.end(),
                                          [](const PreviewRecord& record) {
        return !record.fallback_notes.empty();
    });
    TB_VERIFY(has_fallback);
}

TB_TEST(snapshotLimitsAndSymlinkRejected) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto src = tmp.path() / "src";
    std::filesystem::create_directories(src);
    std::ofstream(src / "a.txt") << "hello";
    std::filesystem::create_symlink(src / "a.txt", src / "link.txt");
    auto res = capture_snapshot(src);
    TB_VERIFY(!res.ok);
    TB_VERIFY(has_diagnostic_code(res.diagnostics, "symlink_not_followed"));

    std::filesystem::remove(src / "link.txt");
    TransferLimits lim;
    lim.max_entries = 1;
    SnapshotOptions opts;
    opts.limits = lim;
    std::ofstream(src / "b.txt") << "world";
    auto res2 = capture_snapshot(src, opts);
    TB_VERIFY(!res2.ok);
    TB_VERIFY(has_diagnostic_code(res2.diagnostics, "entry_limit"));
}

TB_TEST(snapshotRootSymlinkRejected) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    const auto parent = tmp.path();
    const auto source = parent / "source";
    const auto alias = parent / "source-alias";
    std::filesystem::create_directories(source);
    std::ofstream(source / "record.md") << "contents";
    std::error_code error;
    std::filesystem::create_directory_symlink(source, alias, error);
    if (error) TB_SKIP("directory symlinks are not available on this test host");
    const auto result = capture_snapshot(alias);
    TB_VERIFY(!result.ok);
    TB_COMPARE(result.error, std::string("source_symlink"));
}

TB_TEST(concurrentPublishNeverReplacesWinner) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    const auto parent = tmp.path();
    const auto destination = parent / "published";
    std::string error;
    const auto first_stage = make_staged_sibling(destination, &error);
    TB_VERIFY2(!first_stage.empty(), error);
    const auto second_stage = make_staged_sibling(destination, &error);
    TB_VERIFY2(!second_stage.empty(), error);
    std::ofstream(first_stage / "winner.txt") << "first";
    std::ofstream(second_stage / "winner.txt") << "second";

    std::latch ready(3);
    PublishResult first;
    PublishResult second;
    std::thread first_thread([&] {
        ready.count_down();
        ready.wait();
        first = publish_staged(first_stage, destination);
    });
    std::thread second_thread([&] {
        ready.count_down();
        ready.wait();
        second = publish_staged(second_stage, destination);
    });
    ready.count_down();
    ready.wait();
    first_thread.join();
    second_thread.join();

    TB_COMPARE(static_cast<int>(first.ok) + static_cast<int>(second.ok), 1);
    TB_VERIFY(std::filesystem::exists(destination / "winner.txt"));
    std::ifstream input(destination / "winner.txt");
    std::string winner;
    input >> winner;
    TB_COMPARE(winner, first.ok ? std::string("first") : std::string("second"));
    const auto& loser = first.ok ? second : first;
    TB_COMPARE(loser.error, std::string("destination_exists"));
}

TB_TEST(isoDatetimeImportVariants) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    const auto root = tmp.path() / "iso_variants";
    const std::vector<DatetimeVariantCase> cases = {
        {"dt-lower-tz", "01_lower_tz.md", "2026-09-04t10:00:00z", "2026-09-04", "2026-09-04t10:00:00z"},
        {"dt-space-sep", "02_space_sep.md", "2026-09-04 10:00:00Z", "2026-09-04", "2026-09-04T10:00:00Z"},
        {"dt-microsec", "03_microsec.md", "2026-09-04T10:00:00.123456Z", "2026-09-04", "2026-09-04T10:00:00.123456Z"},
        {"dt-comma-frac", "04_comma_frac.md", "2026-09-04T10:00:00,123Z", "2026-09-04", "2026-09-04T10:00:00,123Z"},
        {"dt-nocolon-off", "05_nocolon_off.md", "2026-09-04T10:00:00+0530", "2026-09-04", "2026-09-04T10:00:00+0530"},
        {"dt-hour-off", "06_hour_off.md", "2026-09-04T10:00:00+05", "2026-09-04", "2026-09-04T10:00:00+05"},
        {"dt-rollover", "07_rollover.md", "2026-09-04T24:00:00Z", "2026-09-05", "2026-09-04T24:00:00Z"},
    };
    write_datetime_variants_collection(root, cases);

    auto snap_res = capture_snapshot(root);
    TB_VERIFY2(snap_res.ok, snap_res.error);
    auto insp = inspect_import_source(*snap_res.snapshot);
    TB_VERIFY(insp.valid);

    ImportMapping mapping;
    TypeMapping tm;
    tm.type_name = "note";
    tm.selected = true;
    tm.as_task = true;
    tm.title_field = {"/summary", true};
    tm.due_field = {"/due", true};
    tm.created_field = {"/created", true};
    mapping.type_mappings["note"] = tm;
    TypeMapping um;
    um.type_name = "__untyped__";
    um.is_untyped_bucket = true;
    um.selected = false;
    mapping.type_mappings["__untyped__"] = um;

    const auto preview = build_transfer_preview(*snap_res.snapshot, insp, mapping);
    TB_VERIFY2(preview.blocking_errors.empty(), format_diagnostics(preview.blocking_errors));
    TB_COMPARE(preview.records.size(), cases.size());

    std::unordered_map<std::string, const PreviewRecord*> by_title;
    for (const auto& record : preview.records) by_title[record.native_title] = &record;
    for (const auto& item : cases) {
        const auto found = by_title.find(item.id);
        TB_VERIFY2(found != by_title.end(), item.id);
        TB_VERIFY2(found->second->native_due_iso.has_value(), item.id);
        TB_COMPARE(*found->second->native_due_iso, item.expected_due_date);
        TB_COMPARE(found->second->native_created_iso, item.expected_created_iso);
    }
}

TB_TEST(scalarValueMapIntegralDoubleParity) {
    StatusValueMap status_map;
    status_map.put_for_json_value(JsonValue(1.0), "done");
    status_map.put_for_json_value(JsonValue(std::int64_t{2}), "in_progress");
    status_map.put_for_json_value(JsonValue(JsonValue::Array{JsonValue(1.0)}), "waiting");
    status_map.put_for_json_value(JsonValue(JsonValue::Object{{"level", JsonValue(3.0)}}), "cancelled");

    const auto status_one = status_map.lookup(JsonValue(std::int64_t{1}));
    TB_VERIFY(status_one.has_value());
    TB_COMPARE(*status_one, std::string("done"));
    const auto status_two = status_map.lookup(JsonValue(2.0));
    TB_VERIFY(status_two.has_value());
    TB_COMPARE(*status_two, std::string("in_progress"));
    const auto status_arr = status_map.lookup(JsonValue(JsonValue::Array{JsonValue(std::int64_t{1})}));
    TB_VERIFY(status_arr.has_value());
    TB_COMPARE(*status_arr, std::string("waiting"));
    const auto status_obj =
        status_map.lookup(JsonValue(JsonValue::Object{{"level", JsonValue(std::int64_t{3})}}));
    TB_VERIFY(status_obj.has_value());
    TB_COMPARE(*status_obj, std::string("cancelled"));
    TB_VERIFY(!status_map.lookup(JsonValue(1.5)).has_value());

    PriorityValueMap priority_map;
    priority_map.put_for_json_value(JsonValue(1.0), "low");
    priority_map.put_for_json_value(JsonValue(std::int64_t{3}), "high");
    priority_map.put_for_json_value(JsonValue(JsonValue::Array{JsonValue(1.0)}), "urgent");
    priority_map.put_for_json_value(
        JsonValue(JsonValue::Object{{"weights", JsonValue(JsonValue::Array{JsonValue(2.0)})}}),
        "normal");

    const auto prio_one = priority_map.lookup(JsonValue(std::int64_t{1}));
    TB_VERIFY(prio_one.has_value());
    TB_COMPARE(*prio_one, std::string("low"));
    const auto prio_three = priority_map.lookup(JsonValue(3.0));
    TB_VERIFY(prio_three.has_value());
    TB_COMPARE(*prio_three, std::string("high"));
    const auto prio_arr =
        priority_map.lookup(JsonValue(JsonValue::Array{JsonValue(std::int64_t{1})}));
    TB_VERIFY(prio_arr.has_value());
    TB_COMPARE(*prio_arr, std::string("urgent"));
    const auto prio_nested = priority_map.lookup(
        JsonValue(JsonValue::Object{{"weights", JsonValue(JsonValue::Array{JsonValue(std::int64_t{2})})}}));
    TB_VERIFY(prio_nested.has_value());
    TB_COMPARE(*prio_nested, std::string("normal"));
    TB_VERIFY(!priority_map.lookup(JsonValue(1.5)).has_value());
}

TB_TEST(markdownLenientPercentDecodeAttachment) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    const auto source_root = tmp.path() / "source";
    const auto dest_root = tmp.path() / "dest";
    std::filesystem::create_directories(source_root / "notes" / "assets");
    std::filesystem::create_directories(dest_root);
    const auto source_asset = source_root / "notes" / "assets" / "img one%ZZ.png";
    std::ofstream(source_asset, std::ios::binary) << "PNG_LENIENT";

    TransferPreview preview;
    PreviewRecord record;
    record.source_path = "notes/a.md";
    record.native_id = "11111111-1111-4111-8111-111111111111";
    record.body = "See ![pic](assets/img%20one%ZZ.png) and [doc](assets/img%20one%ZZ.png#top).\n";
    preview.records.push_back(record);
    preview.source_path_to_native_id[record.source_path] = record.native_id;
    preview.native_id_to_dest_rel[record.native_id] = "projects/inbox/tasks/a/task.md";

    MarkdownRewriteRequest req;
    req.source_collection_root = source_root;
    req.dest_workspace_root = dest_root;
    req.preview = &preview;

    const auto res = rewrite_markdown_links(req);
    TB_VERIFY2(res.ok, format_diagnostics(res.diagnostics));
    TB_VERIFY2(res.diagnostics.empty(), format_diagnostics(res.diagnostics));
    TB_COMPARE(res.copied_asset_count, std::size_t{1});

    const auto copied_asset = dest_root / "projects/inbox/tasks/a/assets/img one%ZZ.png";
    TB_VERIFY2(std::filesystem::exists(copied_asset), copied_asset.string());
    TB_COMPARE(read_binary_file(copied_asset), std::string("PNG_LENIENT"));

    const auto body_it = res.rewritten_body_by_source.find("notes/a.md");
    TB_VERIFY(body_it != res.rewritten_body_by_source.end());
    const std::string encoded = nuski::core::Url::percentEncode("assets/img one%ZZ.png", "/");
    TB_COMPARE(body_it->second, "See ![pic](" + encoded + ") and [doc](" + encoded + "#top).\n");
}

TB_TEST_MAIN()
