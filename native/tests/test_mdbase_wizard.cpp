// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/mdbase_transfer_wizard.h"
#include "storage/workspace_store.h"
#include "storage/workspace_scanner.h"
#include <nuski/core/event_loop.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/text_controls.h>
#include <fstream>
using namespace todobench;
namespace fs = std::filesystem;
namespace ui = nuski::ui;
using mdbase_transfer::TransferOutcome;
using mdbase_transfer::TransferResult;
namespace {
const auto fixture = fs::path(__FILE__).parent_path() / "fixtures/mdbase-v03-minimal";

template <class T> T* lookup(ui::Widget& root, std::string_view text) {
    if (auto* match = dynamic_cast<T*>(&root); match && root.accessibleName.find(text) != std::string::npos)
        return match;
    for (const auto& child : root.children())
        if (auto* found = lookup<T>(*child, text))
            return found;
    return nullptr;
}
template <class T> T& named(ui::Widget& root, std::string_view text) {
    auto* result = lookup<T>(root, text);
    TB_VERIFY2(result, text);
    return *result;
}
void wait_idle(nuski::EventLoop& loop, auto& dialog) {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (dialog.is_running() && std::chrono::steady_clock::now() < end)
        loop.runOnce(10);
    TB_VERIFY(!dialog.is_running());
}
struct Import {
    tb::test::TempDir temp;
    fs::path source = temp.path() / "collection", dest = temp.path() / "imported";
    nuski::EventLoop loop;
    MdbaseImportWizard wizard{&loop};
    explicit Import(int extra_tasks = 0) {
        fs::copy(fixture, source, fs::copy_options::recursive);
        std::ofstream(source / "tasks/a.md")
            << "---\nid: task-1\ntitle: Hello minimal\nstatus: todo\npriority: high\nextra: {notes: ['mapped "
               "text']}\n---\noriginal\n";
        std::ofstream(source / "tasks/needs-default.md")
            << "---\nid: task-2\ntitle: Needs default\nextra: {notes: [null]}\n---\nretained text\n";
        for (int index = 0; index < extra_tasks; ++index) {
            std::ofstream(source / ("tasks/extra-" + std::to_string(index) + ".md"))
                << "---\nid: extra-" << index << "\ntitle: Extra task " << index << "\nstatus: todo\n---\n"
                << std::string(4096, 'x') << "\n";
        }
        wizard.set_source_path(source);
        wizard.go_next();
        wait();
        TB_COMPARE(wizard.current_page(), 1);
        auto& include = named<ui::CheckBox>(wizard, "Import task (");
        include.setChecked(true);
        auto* parent = include.parent();
        TB_VERIFY(parent);
        for (size_t i = 0; i < parent->children().size(); ++i) {
            if (parent->children()[i].get() == &include)
                fields = parent->children().at(i + 1).get();
        }
        TB_VERIFY(fields);
        named<ui::LineEdit>(*fields, "Title / display name").setText("/title");
    }
    ui::Widget* fields = nullptr;
    void wait() { wait_idle(loop, wizard); }
    void review(const std::string& body) {
        named<ui::LineEdit>(*fields, "Body").setText(body);
        wizard.set_destination_path(dest);
        TB_VERIFY(wizard.go_next());
        wait();
        TB_COMPARE(wizard.current_page(), 2);
        named<ui::CheckBox>(wizard, "I reviewed").setChecked(true);
    }
    void start() {
        TB_VERIFY(wizard.go_next());
        TB_COMPARE(wizard.current_page(), 3);
        TB_VERIFY(wizard.is_running());
    }
};
} // namespace
TB_TEST(sourceSnapshotDoesNotBlockPageValidation) {
    nuski::EventLoop loop;
    MdbaseImportWizard wizard(&loop);
    TB_VERIFY(wizard.find("mdbaseSourcePath"));
    wizard.set_source_path(fixture);
    TB_VERIFY(!wizard.go_next());
    TB_COMPARE(wizard.current_page(), 0);
    TB_VERIFY(wizard.is_running());
    TB_VERIFY(named<ui::Button>(wizard, "Cancel scan").visible);
    wait_idle(loop, wizard);
    TB_COMPARE(wizard.current_page(), 1);
    auto* records = wizard.find("mdbaseRecordSelection");
    TB_VERIFY(records);
    TB_VERIFY(named<ui::CheckBox>(*records, "tasks/a.md").states.checked);
}
TB_TEST(nonTaskMappingsObserveStatusAndPriority) {
    Import test;
    named<ui::ComboBox>(*test.fields, "Kind").select(1);
    named<ui::LineEdit>(*test.fields, "Status").setText("/status");
    named<ui::LineEdit>(*test.fields, "Priority").setText("/priority");
    named<ui::Button>(test.wizard, "Refresh observed").clicked.emit();
    test.wait();
    TB_VERIFY(lookup<ui::ComboBox>(test.wizard, "Status \"todo\""));
    TB_VERIFY(lookup<ui::ComboBox>(test.wizard, "Priority \"high\""));
}
TB_TEST(mapBodiesFollowsPointersAndKeepsNullBodies) {
    Import test;
    test.review("/extra/notes/0");
    test.start();
    test.wait();
    TB_VERIFY(test.wizard.import_succeeded());
    auto snapshot = WorkspaceScanner{}.scan(test.dest);
    TB_COMPARE(snapshot.tasks.size(), 2u);
    for (const auto& [id, task] : snapshot.tasks) {
        TB_VERIFY2(task.body.find(task.title == "Hello minimal" ? "mapped text" : "retained text") !=
                       std::string::npos,
                   id);
    }
}
TB_TEST(mapBodiesBlocksNonStrings) {
    Import test;
    test.review("/extra/notes");
    TB_VERIFY(lookup<ui::Label>(test.wizard, "[invalid_body]"));
    TB_VERIFY(!test.wizard.go_next());
    TB_VERIFY(!fs::exists(test.dest));
}
static void verify_rejection(bool cancel) {
    Import test(cancel ? 80 : 0);
    test.review("");
    if (!cancel)
        std::ofstream(test.source / "tasks/a.md", std::ios::app) << "external change";
    test.start();
    if (cancel)
        test.wizard.reject();
    test.wait();
    TB_COMPARE(test.wizard.current_page(), 4);
    TB_VERIFY(!test.wizard.import_succeeded());
    tb::test::SignalRecorder<bool> finished;
    auto connection = finished.connect(test.wizard.finished);
    TB_VERIFY(test.wizard.go_next());
    TB_COMPARE(finished.count(), 1u);
    TB_VERIFY(!std::get<0>(finished.at(0)));
    TB_VERIFY(!fs::exists(test.dest));
}
TB_TEST(failedResultClosesWithReject) { verify_rejection(false); }
TB_TEST(cancelledResultClosesWithReject) { verify_rejection(true); }
TB_TEST(exportScansInventoryAndPublishes) {
    tb::test::TempDir temp;
    auto root = temp.path() / "workspace", dest = temp.path() / "export";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Test").status, SaveStatus::Saved);
    nuski::EventLoop loop;
    MdbaseExportDialog dialog(root, 1, 0, 2, &loop);
    TB_VERIFY(dialog.is_running());
    wait_idle(loop, dialog);
    TB_VERIFY(lookup<ui::Label>(dialog, "0 attachments"));
    TB_VERIFY(lookup<ui::Label>(dialog, "Warnings and diagnostics: 2"));
    tb::test::SignalRecorder<TransferResult> results;
    auto connection = results.connect(dialog.exportFinished);
    dialog.set_destination(dest);
    dialog.start_export();
    wait_idle(loop, dialog);
    TB_COMPARE(results.count(), 1u);
    TB_COMPARE(std::get<0>(results.at(0)).outcome, TransferOutcome::Succeeded);
    TB_VERIFY(fs::is_regular_file(dest / "mdbase.yaml"));
}
TB_TEST(exportCancellationIsSafe) {
    tb::test::TempDir temp;
    auto root = temp.path() / "workspace", dest = temp.path() / "export";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Test").status, SaveStatus::Saved);
    auto project_dir = fs::path(WorkspaceScanner{}.scan(root).projects.begin()->second.source_path).parent_path();
    WorkspaceStore store(root);
    for (int index = 0; index < 80; ++index) {
        TaskRecord task;
        task.id = "00000000-0000-4000-8000-" + std::string(12 - std::to_string(index).size(), '0') + std::to_string(index);
        task.title = "Export item " + std::to_string(index);
        task.body = std::string(4096, 'y');
        task.source_path = (project_dir / "tasks" / ("item-" + std::to_string(index)) / "task.md").string();
        TB_COMPARE(store.create_task(task).status, SaveStatus::Saved);
    }
    nuski::EventLoop loop;
    {
        MdbaseExportDialog scanning(root, 1, 80, 0, &loop);
        scanning.reject();
        TB_VERIFY(!scanning.visible);
    }
    MdbaseExportDialog dialog(root, 1, 80, 0, &loop);
    tb::test::SignalRecorder<TransferResult> results;
    auto connection = results.connect(dialog.exportFinished);
    dialog.set_destination(dest);
    dialog.start_export();
    dialog.reject();
    wait_idle(loop, dialog);
    TB_COMPARE(std::get<0>(results.at(0)).outcome, TransferOutcome::Cancelled);
    TB_VERIFY(!fs::exists(dest));
    TB_VERIFY(fs::exists(root));
}
TB_TEST_MAIN()
