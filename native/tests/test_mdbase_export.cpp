// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/workspace_controller.h"
#include "storage/mdbase_bridge_client.h"
#include "storage/mdbase_export.h"
#include "storage/mdbase_transfer.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <nuski/core/json.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

using namespace todobench;
using namespace todobench::mdbase_transfer;

namespace {

using nuski::core::JsonValue;

std::string read_binary_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::filesystem::path create_sample_workspace(const std::filesystem::path& root, bool with_nested) {
    std::string err;
    (void)WorkspaceStore::create_workspace(root, "ExportTest");
    WorkspaceScanner scanner;
    auto snap = scanner.scan(root);
    auto inbox = snap.projects.begin()->first;
    WorkspaceController ctrl;
    ctrl.open_workspace(root, err);
    std::string task_id;
    std::string sub_id;
    std::string proj2;
    ctrl.create_task(inbox, "Root task", task_id, err);
    ctrl.create_subtask(task_id, "Subtask", sub_id, err);
    if (with_nested) {
        ctrl.create_project("ChildProj", inbox, proj2, err);
        std::string t2;
        ctrl.create_task(proj2, "Child project task", t2, err);
        auto task_rec = ctrl.snapshot().tasks.at(task_id);
        auto assets = std::filesystem::path(task_rec.source_path).parent_path() / "assets";
        std::filesystem::create_directories(assets);
        std::ofstream(assets / "image.png", std::ios::binary) << "PNGFAKE";
    }
    auto task = ctrl.snapshot().tasks.at(task_id);
    task.due_yaml = "2026-09-04";
    task.recurrence_yaml = "enabled: true\nmode: fixed_calendar\ninterval: 1\nunit: weeks\n";
    ctrl.save_task(task);
    return root;
}

bool has_diagnostic_code(const std::vector<TransferDiagnostic>& diagnostics, std::string_view code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [code](const TransferDiagnostic& diag) {
        return diag.code == code;
    });
}

}  // namespace

TB_TEST(emptyWorkspaceExportsAndValidates) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws";
    auto out = tmp.path() / "out_coll";
    TB_VERIFY(WorkspaceStore::create_workspace(ws, "Empty").status == SaveStatus::Saved);
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = out;
    auto res = export_workspace(req);
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error);
    TB_VERIFY(std::filesystem::exists(out / "mdbase.yaml"));
    TB_VERIFY(std::filesystem::exists(out / "_types/task.md"));
    TB_VERIFY(std::filesystem::exists(out / "_types/project.md"));
    TB_VERIFY(std::filesystem::exists(out / ".todobench/mdbase_export_report.json"));

    todobench::mdbase::CollectionHandle handle;
    std::string oerr;
    auto open = todobench::mdbase::open_collection(out, handle, &oerr);
    TB_VERIFY2(open.valid, oerr);
    auto insp = handle.inspect();
    TB_VERIFY(insp.valid);
    const auto& types = todobench::mdbase::json::get<JsonValue::Array>(insp.result, "types");
    TB_VERIFY2(types.size() == std::size_t{2}, res.error);
    TB_VERIFY(std::filesystem::exists(ws / "settings.json"));
}

TB_TEST(nestedProjectsPreserveLayout) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws2";
    auto out = tmp.path() / "out2";
    create_sample_workspace(ws, true);
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = out;
    auto res = export_workspace(req);
    std::string diag_msg = res.diagnostics.empty() ? std::string{} : res.diagnostics[0].message;
    TB_VERIFY2(res.outcome == TransferOutcome::Succeeded, res.error + " " + diag_msg);

    WorkspaceScanner scanner;
    auto snap = scanner.scan(ws);
    bool found_asset = false;
    for (const auto& [id, task] : snap.tasks) {
        (void)id;
        auto src_asset = std::filesystem::path(task.source_path).parent_path() / "assets/image.png";
        if (std::filesystem::exists(src_asset)) {
            std::string rel =
                std::filesystem::relative(std::filesystem::path(task.source_path).parent_path(), ws)
                    .generic_string();
            auto out_asset = out / rel / "assets/image.png";
            TB_VERIFY2(std::filesystem::exists(out_asset), out_asset.string());
            TB_COMPARE(read_binary_file(src_asset), read_binary_file(out_asset));
            found_asset = true;
        }
    }
    TB_VERIFY(found_asset);

    todobench::mdbase::CollectionHandle handle;
    std::string oerr;
    TB_VERIFY(todobench::mdbase::open_collection(out, handle, &oerr).valid);
    for (const auto& [id, task] : snap.tasks) {
        (void)id;
        std::string rel =
            std::filesystem::relative(std::filesystem::path(task.source_path), ws).generic_string();
        JsonValue::Object in;
        in["path"] = rel;
        auto read_res = handle.read(in);
        TB_VERIFY(read_res.valid);
        const auto& front =
            todobench::mdbase::json::get<JsonValue::Object>(read_res.result, "frontmatter");
        TB_VERIFY(front.contains("todobench_project_link"));
    }
}

TB_TEST(existingDestinationIsError) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    auto ws = tmp.path() / "ws3";
    auto out = tmp.path() / "out3";
    TB_VERIFY(WorkspaceStore::create_workspace(ws, "Empty3").status == SaveStatus::Saved);
    std::filesystem::create_directories(out);
    ExportRequest req;
    req.workspace_root = ws;
    req.destination = out;
    auto res = export_workspace(req);
    TB_VERIFY(res.outcome != TransferOutcome::Succeeded);
    TB_VERIFY(has_diagnostic_code(res.diagnostics, "destination_exists"));
}

TB_TEST(throwingProgressCleansStaging) {
    tb::test::TempDir tmp;
    TB_VERIFY(tmp.is_valid());
    const auto root = tmp.path();
    const auto workspace = root / "ws-throw";
    const auto destination = root / "out-throw";
    create_sample_workspace(workspace, false);

    ExportRequest request;
    request.workspace_root = workspace;
    request.destination = destination;
    request.progress = [](const std::string& phase, uint64_t, uint64_t) {
        if (phase == "copy") throw std::runtime_error("injected progress failure");
        return true;
    };
    const auto result = export_workspace(request);
    TB_VERIFY(result.outcome != TransferOutcome::Succeeded);
    TB_VERIFY(!std::filesystem::exists(destination));
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        const std::string name = entry.path().filename().string();
        TB_VERIFY2(!name.starts_with(".todobench-stage-"), name);
    }
}

TB_TEST_MAIN()
