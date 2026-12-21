// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/main_window.h"
#include "app/mdbase_transfer_wizard.h"
#include "app/task_schedule_editor.h"
#include "domain/timezone.h"
#include "storage/front_matter_codec.h"
#include "storage/workspace_archive.h"

#include <nuski/core/unicode_norm.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <set>

namespace todobench {
namespace ui = nuski::ui;
namespace win = nuski::window;
namespace {
using ui::LineEdit;
using ui::ModalDialog;
using ui::TextEdit;
using ui::VirtualList;
std::string trim(const std::string& s) {
    auto first = s.find_first_not_of(" \t\r\n");
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}
std::string project_label(const WorkspaceSnapshot& data, std::string id) {
    std::set<std::string> seen;
    std::string name;
    while (data.projects.contains(id) && seen.insert(id).second) {
        const auto& p = data.projects.at(id);
        name = p.display_name + (name.empty() ? "" : " / " + name);
        id = p.parent_id;
    }
    return name;
}
std::vector<std::string> sibling_order(const WorkspaceSnapshot& data, const std::string& project,
                                       const std::string& parent, const std::string& source) {
    std::vector<const TaskRecord*> siblings;
    for (const auto& [id, task] : data.tasks)
        if (id != source && task.project_id == project && task.parent_id == parent) siblings.push_back(&task);
    std::vector<std::string> order;
    for (auto* task : sort_task_refs(std::move(siblings), TaskSort::Manual))
        order.push_back(task->id);
    return order;
}
void dialog_buttons(ModalDialog& dialog, std::string caption = "OK") {
    const nuski::WeakRef<ModalDialog> self(dialog);
    auto& cancel = dialog.buttonBar.emplace<ui::Button>("Cancel", ui::ButtonVariant::Ghost);
    cancel.keep(cancel.clicked.connect(self, &ModalDialog::reject));
    auto& ok = dialog.buttonBar.emplace<ui::Button>(std::move(caption), ui::ButtonVariant::Primary);
    ok.keep(ok.clicked.connect(self, &ModalDialog::accept));
}
LineEdit& input(ModalDialog& dialog, std::string name, std::string initial) {
    dialog.body.emplace<ui::Label>(name);
    auto& edit = dialog.body.emplace<LineEdit>(std::move(initial));
    edit.semanticId = name;
    edit.select(0, edit.text().size());
    dialog.initialFocus = nuski::WeakRef<ui::Widget>(edit);
    nuski::WeakRef<ModalDialog> self(dialog);
    edit.keep(edit.enterPressed.connect(self, &ModalDialog::accept));
    edit.keep(edit.escapePressed.connect(self, &ModalDialog::reject));
    return edit;
}
VirtualList& choices(ModalDialog& dialog, std::vector<VirtualList::Item> items) {
    auto& list = dialog.body.emplace<VirtualList>(std::move(items));
    list.flexGrow = 1;
    list.reorderable = false;
    list.select(0);
    list.keep(list.activated.connect(nuski::WeakRef<ModalDialog>(dialog),
                                     [](auto& d, std::string, bool) { d.accept(); }));
    return list;
}
void copy_pane(ui::FlexBox& row, std::string name, std::string content) {
    auto& col = row.emplace<ui::FlexBox>(ui::Direction::Column, 5);
    col.flexGrow = 1;
    col.emplace<ui::Label>(std::move(name));
    auto& edit = col.emplace<TextEdit>(std::move(content));
    edit.flexGrow = 1;
    edit.readOnly = true;
    edit.wordWrap = true;
}
} // namespace

void MainWindow::present(std::unique_ptr<Dialog> dialog) {
    ctx_.invoke([&](auto& c) { push(std::move(dialog), c); });
    request_redraw();
}
void MainWindow::message(std::string title, std::string text) {
    if (!ctx_.alive()) {
        status(text);
        return;
    }
    auto dialog = std::make_unique<Dialog>(title);
    dialog->preferred = {600, 400};
    auto& body = dialog->body.emplace<TextEdit>(std::move(text));
    body.flexGrow = 1;
    body.readOnly = true;
    body.wordWrap = true;
    button(dialog->buttonBar, "close", "Close", [d = dialog.get()] { d->reject(); });
    present(std::move(dialog));
}
void MainWindow::confirm(std::string title, std::string text, Callback action) {
    auto dialog = std::make_unique<Dialog>(title);
    dialog->preferred.width = 510;
    dialog->body.emplace<Label>(text).wordWrap = true;
    dialog_buttons(*dialog, "Confirm");
    dialog->keep(dialog->finished.connect(guarded([action](bool yes) {
        if (yes) action();
    })));
    present(std::move(dialog));
}
void MainWindow::prompt(std::string title, std::string initial, Input action) {
    auto dialog = std::make_unique<Dialog>(title);
    auto& field = input(*dialog, title.find("task") != title.npos ? "Title" : "Name", initial);
    dialog_buttons(*dialog);
    dialog->keep(dialog->finished.connect(guarded([&field, action](bool ok) {
        const auto text = trim(field.text());
        if (ok && !text.empty()) action(text);
    })));
    present(std::move(dialog));
}
void MainWindow::choose(std::string title, Choices items, Input action) {
    if (items.empty()) return message(title, "No items available.");
    auto dialog = std::make_unique<Dialog>(title);
    dialog->preferred = {540, 400};
    auto& list = choices(*dialog, std::move(items));
    dialog->initialFocus = nuski::WeakRef<Widget>(list);
    dialog_buttons(*dialog);
    dialog->keep(dialog->finished.connect(guarded([&list, action](bool ok) {
        if (ok && list.currentIndex() < list.items().size()) action(list.value);
    })));
    present(std::move(dialog));
}

void MainWindow::show_conflict() {
    if (conflict_ || !current()) return;
    paused_ = true;
    if (autosave_) options_.loop->cancelTimer(std::exchange(autosave_, 0));
    feedback_->accessibleName = "Save conflict";
    if (!ctx_.alive()) return;
    std::ifstream in(current()->source_path, std::ios::binary);
    if (!in) return message("Conflict", "The disk copy cannot be read. Your draft remains open.");
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    const auto hash = WorkspaceStore::hash_bytes(bytes);
    const auto local = draft();
    conflict_ = true;
    auto dialog = std::make_unique<Dialog>("This task also changed in the folder");
    dialog->preferred = {960, 680};
    auto& row = dialog->body.emplace<Box>(ui::Direction::Row, 10);
    row.flexGrow = 2;
    copy_pane(row, "Your draft", serialize_task_markdown(local));
    copy_pane(row, "Disk copy", bytes);
    dialog->body.emplace<Label>("Merged notes (keeps your draft’s properties)");
    auto& merged = dialog->body.emplace<TextEdit>(local.body);
    merged.flexGrow = 1;
    merged.wordWrap = true;
    auto resolution = std::make_shared<std::optional<ConflictResolution>>();
    button(dialog->buttonBar, "cancel", "Cancel", [d = dialog.get()] { d->reject(); });
    for (const auto& choice : std::initializer_list<std::pair<std::string, ConflictResolution>>{
             {"Keep disk", ConflictResolution::UseDisk},
             {"Keep local", ConflictResolution::UseLocal},
             {"Save merged", ConflictResolution::UseMerged}}) {
        const auto mode = choice.second;
        button(dialog->buttonBar, choice.first, choice.first, [resolution, mode, d = dialog.get()] {
            *resolution = mode;
            d->accept();
        });
    }
    dialog->keep(dialog->finished.connect(guarded([this, resolution, hash, local, &merged](bool ok) {
        conflict_ = false;
        if (!ok || !*resolution) return;
        std::string error;
        if (!controller_.resolve_task_conflict(local, **resolution, merged.text(), error, hash))
            return message("Conflict", error);
        load_task(local.id);
        refresh_view();
        handle_external_change();
    })));
    present(std::move(dialog));
}

void MainWindow::show_diagnostics() {
    if (!workspace_ready_ || !flush_pending_edits()) return;
    auto dialog = std::make_unique<Dialog>("Workspace Diagnostics");
    dialog->preferred = {730, 490};
    Choices rows;
    for (const auto& d : snapshot().diagnostics)
        rows.push_back({d.path, d.message, d.path});
    if (rows.empty()) dialog->body.emplace<Label>("No diagnostics.");
    auto& list = dialog->body.emplace<List>(std::move(rows));
    list.flexGrow = 1;
    list.reorderable = false;
    list.select(0);
    auto& import =
        button(dialog->buttonBar, "importDuplicate", "Import duplicate", [this, &list, d = dialog.get()] {
            const auto path = list.value;
            d->accept();
            std::string id, error;
            const bool ok = controller_.import_duplicate_as_separate(path, id, error);
            completed(ok, error, id);
        });
    auto update = [this, &list, &import] {
        import.states.enabled = writable() && list.currentIndex() < list.items().size() &&
                                list.items()[list.currentIndex()].title == "duplicate task id";
    };
    update();
    list.keep(list.selectionChanged.connect(guarded([update](std::string) { update(); })));
    button(dialog->buttonBar, "close", "Close", [d = dialog.get()] { d->reject(); });
    present(std::move(dialog));
}

OpenViewTab MainWindow::from_saved(const SavedView& v) {
    return {v.name,
            v.filter_expression,
            v.sort,
            {},
            0,
            false,
            v.layout,
            v.hidden_columns,
            v.expanded_task_ids,
            v.expansion_initialized};
}
void MainWindow::new_tab() {
    auto dialog = std::make_unique<Dialog>("New view tab");
    dialog->preferred = {540, 450};
    auto& name = input(*dialog, "Name", "New view");
    auto& search = dialog->body.emplace<LineEdit>();
    search.placeholder = "Search projects and saved views…";
    std::vector<OpenViewTab> sources{{"All Tasks", {}, TaskSort::Manual, {}, 0, false}};
    for (const auto& p : projects())
        sources.push_back({"Project: " + p.title, "project:" + p.key, TaskSort::Manual, {}, 0, false});
    for (const auto& v : settings_.saved_views) {
        auto source = from_saved(v);
        source.name = "Saved view: " + source.name;
        sources.push_back(std::move(source));
    }
    Choices rows;
    for (size_t i = 0; i < sources.size(); ++i)
        rows.push_back({std::to_string(i), sources[i].name, {}});
    auto& list = choices(*dialog, rows);
    search.keep(search.changed.connect(guarded([rows, &list](std::string query) {
        Choices filtered;
        for (const auto& row : rows)
            if (nuski::core::caseFold(row.title).find(nuski::core::caseFold(query)) != query.npos)
                filtered.push_back(row);
        list.setItems(std::move(filtered));
        list.select(0);
    })));
    dialog_buttons(*dialog);
    dialog->keep(dialog->finished.connect(guarded([this, &list, &name, sources](bool ok) {
        if (!ok || list.value.empty() || trim(name.text()).empty()) return;
        auto tab = sources.at(std::stoul(list.value));
        tab.name = trim(name.text());
        append_tab(std::move(tab));
    })));
    present(std::move(dialog));
}

void MainWindow::saved_view(std::string op) {
    if (!workspace_ready_) return;
    if (op == "Save current view")
        return prompt("Save view", "My view", [this](auto name) { save_view(name); });
    Choices views;
    for (const auto& v : settings_.saved_views)
        views.push_back({v.name, v.name, v.filter_expression});
    choose(op, std::move(views), [this, op](std::string name) {
        auto& saved = settings_.saved_views;
        auto it = std::ranges::find(saved, name, &SavedView::name);
        if (it == saved.end()) return;
        if (op == "Open saved view") return open_tab(from_saved(*it), true);
        confirm("Delete saved view", "Delete " + name + "?", [this, name] {
            std::erase_if(settings_.saved_views, [&](const auto& v) { return v.name == name; });
            persist_settings();
        });
    });
}
void MainWindow::save_view(std::string name) {
    sync_tab();
    const auto& t = active();
    SavedView view{name,
                   t.filter_expression,
                   t.sort,
                   t.layout,
                   t.hidden_columns,
                   t.expanded_task_ids,
                   t.expansion_initialized};
    auto& views = settings_.saved_views;
    auto found = std::ranges::find_if(
        views, [&](const auto& v) { return nuski::core::caseFold(v.name) == nuski::core::caseFold(name); });
    if (found == views.end())
        views.push_back(view);
    else
        *found = view;
    persist_settings();
    status("Saved view: " + name);
}

MainWindow::Choices MainWindow::projects(bool archived) const {
    Choices result;
    for (const auto& [id, p] : snapshot().projects) {
        if (archived ? !p.archived : project_is_archived(id, snapshot().projects)) continue;
        result.push_back({id, project_label(snapshot(), id), {}});
    }
    std::ranges::sort(result, {}, &List::Item::title);
    return result;
}
void MainWindow::project_action(std::string op) {
    if (!writable()) return;
    auto rows = projects(op == "Restore project");
    if (op == "New project") rows.insert(rows.begin(), {"", "Top level", {}});
    const auto& scope = filter_.active_filter().project_ids;
    if ((op == "Rename project" || op == "Archive project") && scope.size() == 1 &&
        snapshot().projects.contains(scope.front()))
        return change_project(op, scope.front());
    choose(op, std::move(rows), [this, op](auto id) { change_project(op, id); });
}
void MainWindow::change_project(std::string op, std::string id) {
    const auto project = snapshot().projects.find(id);
    if (project == snapshot().projects.end() && !(op == "New project" && id.empty())) return;
    std::string error;
    if (op == "Move task") {
        completed(controller_.move_task_branch(current_task_id_, id, {}, error), error);
    } else if (op == "New project") {
        prompt(op, "New project", [this, id](std::string name) {
            std::string created, error;
            completed(controller_.create_project(name, id, created, error), error);
        });
    } else if (op == "Rename project") {
        prompt(op, project->second.display_name, [this, id](std::string name) {
            std::string error;
            completed(controller_.rename_project(id, name, error), error);
        });
    } else {
        confirm(op, op + " “" + project_label(snapshot(), id) + "”?", [this, id, op] {
            std::string error;
            completed(controller_.archive_project(id, op == "Archive project", error), error);
        });
    }
}

std::string MainWindow::creation_project() const {
    const auto& scope = filter_.active_filter().project_ids;
    if (scope.size() == 1 && snapshot().projects.contains(scope.front())) return scope.front();
    if (current() && tree_->selected_task_ids().size() == 1) return current()->project_id;
    const auto available = projects();
    for (const auto& item : available)
        if (item.title == "Inbox") return item.key;
    return available.empty() ? "" : available.front().key;
}

void MainWindow::completed(bool ok, const std::string& error, std::string id) {
    if (!ok) return message("Workspace operation failed", error);
    if (id.empty()) id = current_task_id_;
    load_task(id);
    refresh_view();
    if (options_.loop) monitor_.request_scan();
}

void MainWindow::create_task_with_title(const std::string& title) {
    if (!writable() || trim(title).empty() || !flush_pending_edits()) return;
    std::string id, error;
    const bool ok = controller_.create_task(creation_project(), trim(title), id, error);
    completed(ok, error, id);
    if (ok) set_details_visible(true);
}
void MainWindow::record_expansion(const std::string& id, bool expanded) {
    auto& tab = active();
    auto& ids = tab.expanded_task_ids;
    if (!tab.expansion_initialized) {
        ids.clear();
        for (const auto& [key, task] : snapshot().tasks)
            if (tree_->is_expanded(key)) ids.push_back(key);
        tab.expansion_initialized = true;
    }
    if (!expanded)
        std::erase(ids, id);
    else if (std::ranges::find(ids, id) == ids.end())
        ids.push_back(id);
}
void MainWindow::create_subtask_with_title(const std::string& title) {
    if (!writable() || !current() || trim(title).empty() || !flush_pending_edits()) return;
    std::string id, error;
    const bool ok = controller_.create_subtask(current_task_id_, trim(title), id, error);
    if (ok) record_expansion(current_task_id_, true);
    completed(ok, error, id);
    if (ok) set_details_visible(true);
}
void MainWindow::duplicate_current_task() {
    if (!writable() || !current() || !flush_pending_edits()) return;
    std::string id, error;
    const bool ok = controller_.duplicate_task(current_task_id_, id, error);
    completed(ok, error, id);
}
void MainWindow::trash_current_task() {
    if (!writable() || !current() || !flush_pending_edits()) return;
    auto result = controller_.trash_task(current_task_id_);
    completed(result.status == TrashStatus::Succeeded, result.message);
}
void MainWindow::restore_task() {
    std::string error;
    Choices items;
    for (const auto& t : TrashStore(snapshot().root_path).list(error))
        items.push_back(
            {t.id, t.title + " (" + std::to_string(t.affected_count) + ")", t.deleted_at + " " + t.preview});
    if (!error.empty()) return message("Trash", error);
    choose("Restore from Trash", std::move(items), [this](auto id) {
        auto r = controller_.restore_trash(id);
        completed(r.status == TrashStatus::Succeeded, r.message);
        if (r.relocated_count) status("Restored to a fallback folder: " + std::to_string(r.relocated_count));
    });
}
void MainWindow::undo_workspace(bool redo) {
    if (!writable() || !flush_pending_edits()) return;
    std::string error;
    completed(redo ? controller_.redo(error) : controller_.undo(error), error);
}
void MainWindow::toggle_current_completion() {
    if (!writable() || !current() || !flush_pending_edits()) return;
    if (current()->status != TaskStatus::Done) return complete(false);
    std::string error;
    completed(controller_.set_task_status(current_task_id_, TaskStatus::Todo, error), error);
}
void MainWindow::complete(bool stop) {
    const auto id = current_task_id_;
    auto finish = [this, id, stop](bool branch) {
        std::string error;
        const bool ok = stop ? controller_.complete_and_stop_repeating(id, branch, error)
                             : controller_.complete_task(id, branch, error);
        completed(ok, error);
    };
    const auto remaining = controller_.unfinished_descendant_count(id);
    if (!remaining) return finish(false);
    choose("Complete task",
           {{"only", "Only this task", "Leave subtasks unchanged"},
            {"branch", "Complete branch", std::to_string(remaining) + " unfinished subtasks"}},
           [finish](auto key) { finish(key == "branch"); });
}
void MainWindow::change_current_status(TaskStatus next) {
    if (!current() || loading_) return;
    const auto previous = current()->status;
    loading_ = true;
    status_->select(static_cast<size_t>(previous));
    loading_ = false;
    if (!writable() || next == previous || !flush_pending_edits()) return;
    if (next == TaskStatus::Done) return complete(false);
    std::string error;
    completed(controller_.set_task_status(current_task_id_, next, error, false), error);
}
void MainWindow::bulk(std::string op, int index) {
    if (!writable() || !flush_pending_edits()) return;
    auto ids = tree_->selected_task_ids();
    if (ids.empty()) return;
    auto apply = [this, op, index, ids] {
        std::string error;
        bool ok;
        if (op == "trash")
            ok = controller_.bulk_trash(ids, error);
        else if (op == "priority")
            ok = controller_.bulk_set_priority(ids, static_cast<Priority>(index), error);
        else
            ok = controller_.bulk_set_status(ids, static_cast<TaskStatus>(index), error);
        completed(ok, error);
    };
    if (op == "trash")
        return confirm("Move selected tasks to Trash", "Move the selected tasks and their subtasks to Trash?",
                       apply);
    if (op == "status" && index == int(TaskStatus::Done))
        return confirm("Complete selected tasks",
                       "Unselected subtasks stay unchanged. Repeating tasks advance to their next date.",
                       apply);
    apply();
}
bool MainWindow::drop_task(std::string source, std::string target, DropPosition pos) {
    if (!writable() || active().sort != TaskSort::Manual || !flush_pending_edits()) return false;
    const auto& tasks = snapshot().tasks;
    if (!tasks.contains(source) || !tasks.contains(target) || source == target) return false;
    const auto dest = tasks.at(target);
    const auto parent = pos == DropPosition::OnItem ? target : dest.parent_id;
    auto order = sibling_order(snapshot(), dest.project_id, parent, source);
    auto it = std::ranges::find(order, target);
    if (it != order.end() && pos == DropPosition::BelowItem) ++it;
    order.insert(it, source);
    std::string error;
    const bool ok = controller_.move_and_reorder_task(source, dest.project_id, parent, order, error);
    if (ok && pos == DropPosition::OnItem) record_expansion(parent, true);
    completed(ok, error, source);
    return ok;
}

void MainWindow::choose_workspace() {
    if (!pool_) return status("Folder selection needs an event loop.");
    win::FileDialogOptions opts;
    opts.title = "Open workspace directory";
    (void)win::selectFolderDialogAsync(*pool_, *options_.loop, weak(), opts,
                                       [](MainWindow& w, std::optional<std::string> path) {
                                           if (path && !w.quitting_) w.open_workspace(*path);
                                       });
}

void MainWindow::import_attachment() {
    if (!pool_) return status("File selection needs an event loop.");
    win::FileDialogOptions opts;
    opts.title = "Import attachment";
    (void)win::openFileDialogAsync(
        *pool_, *options_.loop, weak(), opts,
        [id = current_task_id_, root = snapshot().root_path](MainWindow& w, Ids paths) {
            if (paths.empty() || !w.writable() || root != w.snapshot().root_path || id != w.current_task_id_ ||
                !w.flush_pending_edits())
                return;
            auto result = w.controller_.attach_file(id, paths.front());
            w.completed(result.success, result.error);
        });
}

void MainWindow::archive(bool importing) {
    if (!pool_) return status("Archive transfer needs an event loop.");
    win::FileDialogOptions opts;
    opts.title = importing ? "Import workspace" : "Export workspace";
    opts.filters = {{"7-Zip archive", {"7z"}}};
    if (!importing) {
        opts.defaultName = "TodoBench.7z";
        (void)win::saveFileDialogAsync(
            *pool_, *options_.loop, weak(), opts,
            [root = snapshot().root_path](MainWindow& w, std::optional<std::string> file) {
                if (!file || w.snapshot().root_path != root) return;
                Path dest(*file);
                if (dest.extension() != ".7z") dest += ".7z";
                w.run_archive(false, root, dest);
            });
        return;
    }
    (void)win::openFileDialogAsync(*pool_, *options_.loop, weak(), opts, [](MainWindow& w, Ids paths) {
        if (paths.empty() || !w.pool_) return;
        win::FileDialogOptions folder;
        folder.title = "Choose import destination";
        (void)win::selectFolderDialogAsync(
            *w.pool_, *w.options_.loop, w.weak(), folder,
            [source = Path(paths.front())](MainWindow& owner, std::optional<std::string> dir) {
                if (dir) owner.run_archive(true, source, Path(*dir) / source.stem());
            });
    });
}

void MainWindow::run_archive(bool importing, Path source, Path dest) {
    if (!pool_ || !ctx_.alive() || transfer_active_ || !flush_pending_edits()) return;
    auto dialog = std::make_unique<Dialog>(importing ? "Importing workspace…" : "Exporting workspace…");
    dialog->closable = false;
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto& bar = dialog->body.emplace<ui::ProgressBar>();
    button(dialog->buttonBar, "cancel", "Cancel", [cancel] { cancel->store(true); });
    dialog->keep(dialog->finished.connect(guarded([cancel](bool) { cancel->store(true); })));
    auto progress = [poster = options_.loop->poster(), self = weak(), ref = nuski::WeakRef<ui::ProgressBar>(bar),
                     cancel](uint64_t done, uint64_t total) {
        const float value = total ? float(done) / total : 0.f;
        poster.post(ref, [self, value](auto& bar) {
            bar.setProgress(value);
            self.invoke([](MainWindow& w) { w.request_redraw(); });
        });
        return !cancel->load();
    };
    auto work = [importing, source, dest, progress] {
        try {
            if (importing) return WorkspaceArchive::import_workspace(source, dest, {}, progress);
            return WorkspaceArchive::export_workspace(source, dest, {}, progress);
        } catch (const std::exception& error) {
            return ArchiveOperationResult{false, {}, error.what()};
        }
    };
    auto done = [ref = nuski::WeakRef<Dialog>(*dialog)](MainWindow& w, ArchiveOperationResult result) {
        ref.invoke([](Dialog& d) { d.accept(); });
        w.transfer_active_ = false;
        w.update_actions();
        if (result.success)
            w.status("Archive transfer completed: " + result.path.string());
        else
            w.message("Archive transfer", result.error);
    };
    transfer_active_ = true;
    update_actions();
    present(std::move(dialog));
    (void)pool_->submitTo(*options_.loop, weak(), work, done);
}

void MainWindow::export_as_mdbase() {
    if (transfer_active_ || !workspace_ready_ || !flush_pending_edits()) return;
    const auto& s = snapshot();
    transfer(std::make_unique<MdbaseExportDialog>(s.root_path, s.projects.size(), s.tasks.size(),
                                                  s.diagnostics.size(), options_.loop, pool_.get()));
}
void MainWindow::import_from_mdbase() {
    if (transfer_active_ || !flush_pending_edits()) return;
    transfer(std::make_unique<MdbaseImportWizard>(options_.loop, pool_.get()));
}
void MainWindow::transfer(std::unique_ptr<Dialog> dialog) {
    if (!ctx_.alive()) return;
    transfer_active_ = true;
    update_actions();
    auto* wizard = dynamic_cast<MdbaseImportWizard*>(dialog.get());
    dialog->keep(dialog->finished.connect(guarded([this, wizard](bool accepted) {
        transfer_active_ = false;
        update_actions();
        if (!accepted || !wizard || !wizard->import_succeeded()) return;
        auto path = wizard->imported_workspace_path();
        if (path.empty()) return;
        if (wizard->open_imported_workspace_requested()) return open_workspace(path);
        confirm("Import succeeded", "Open imported workspace at " + path.string() + "?",
                [this, path] { open_workspace(path); });
    })));
    present(std::move(dialog));
}

std::string MainWindow::zone() const {
    return is_valid_iana_timezone(settings_.timezone) ? settings_.timezone : system_iana_timezone_id();
}
void MainWindow::rebuild_schedule() {
    std::vector<ScheduledReminder> schedule;
    const auto timezone = zone();
    for (const auto& [id, t] : snapshot().tasks) {
        if (t.status == TaskStatus::Done || t.status == TaskStatus::Cancelled ||
            project_is_archived(t.project_id, snapshot().projects))
            continue;
        const auto due = parse_iso_date(t.due_yaml);
        if (!due.valid()) continue;
        std::vector<ReminderOffset> offsets;
        for (const auto& item : parse_reminder_edit_items(t.reminders_yaml))
            offsets.push_back({item.id, item.minutes_before});
        auto at = ZonedDateTime::from_civil(due, {9, 0}, timezone).instant;
        auto events = schedule_reminders(id, id + "@" + t.due_yaml, at, offsets);
        schedule.insert(schedule.end(), events.begin(), events.end());
    }
    scheduler_.replace_schedule(std::move(schedule));
    auto delivered = settings_.delivered_reminder_keys;
    delivered.insert(delivered.end(), settings_.dismissed_reminder_keys.begin(),
                     settings_.dismissed_reminder_keys.end());
    scheduler_.restore_delivered(delivered);
    std::unordered_map<std::string, InstantMs> snoozed;
    for (const auto& [key, text] : settings_.snoozed_reminder_until) {
        auto at = parse_iso_utc_or_offset(text);
        if (at.valid) snoozed[key] = at;
    }
    scheduler_.restore_snoozed(snoozed);
    actions_.find("task.reminders")->label = "Reminders (" + std::to_string(pending_reminders().size()) + ")…";
}

void MainWindow::persist_reminders() {
    std::unordered_set<std::string> keys;
    for (const auto& r : scheduler_.schedule())
        keys.insert(reminder_delivery_key(r));
    std::erase_if(settings_.dismissed_reminder_keys, [&](const auto& k) { return !keys.contains(k); });
    settings_.delivered_reminder_keys = scheduler_.delivered_keys();
    settings_.snoozed_reminder_until.clear();
    for (const auto& [key, time] : scheduler_.snoozed_values())
        settings_.snoozed_reminder_until[key] = time.format_iso_utc_ms();
    persist_settings();
}
void MainWindow::missed_reminders() {
    const auto now = now_utc();
    const auto missed = scheduler_.missed_summary(now);
    if (!missed.count) return;
    for (const auto& r : scheduler_.schedule())
        if (scheduler_.is_due(r, now)) scheduler_.mark_delivered(r);
    persist_reminders();
    status(std::to_string(missed.count) + " missed reminder(s). Open Task → Reminders to review.");
}
bool MainWindow::notify_reminder(const ScheduledReminder& event) {
    const auto task = snapshot().tasks.find(event.task_id);
    if (task == snapshot().tasks.end()) return false;
    const auto text = "Reminder: " + task->second.title;
    status(text);
    if (notifications_) notifications_->show("TodoBench", text);
    return true;
}
void MainWindow::check_reminders() {
    if (!workspace_ready_ || quitting_) return;
    const auto now = now_utc();
    if (today_ != ZonedDateTime::from_instant(now, zone()).date && !filter_.active_filter().due_period.empty())
        refresh_view();
    if (scheduler_.deliver_due(now) > 0) persist_reminders();
    auto& label = actions_.find("task.reminders")->label;
    const auto updated = "Reminders (" + std::to_string(pending_reminders().size()) + ")…";
    if (updated != label) {
        label = updated;
        request_redraw();
    }
}
std::vector<ScheduledReminder> MainWindow::pending_reminders() const {
    std::vector<ScheduledReminder> result;
    const auto now = now_utc();
    const std::unordered_set<std::string> dismissed(settings_.dismissed_reminder_keys.begin(),
                                                    settings_.dismissed_reminder_keys.end());
    for (const auto& r : scheduler_.schedule()) {
        const auto* later = scheduler_.snoozed_until(r);
        if ((later ? *later : r.fire_at) <= now && !dismissed.contains(reminder_delivery_key(r)))
            result.push_back(r);
    }
    return result;
}

void MainWindow::update_inbox(List& list) {
    Choices items;
    for (const auto& event : pending_reminders()) {
        const auto found = snapshot().tasks.find(event.task_id);
        if (found == snapshot().tasks.end()) continue;
        const auto& task = found->second;
        auto due = ZonedDateTime::from_instant(event.due_at, zone());
        items.push_back({reminder_delivery_key(event), task.title,
                         project_label(snapshot(), task.project_id) + " — due " + due.date.format_iso_date() +
                             " " + due.time.format_hm()});
    }
    actions_.find("task.reminders")->label = "Reminders (" + std::to_string(items.size()) + ")…";
    list.setItems(std::move(items));
    if (list.currentIndex() == List::none) list.select(0);
    for (auto id : {"Open task", "Snooze…", "Dismiss"}) {
        if (auto* b = list.parent()->parent()->find(id))
            b->states.enabled = !list.items().empty() && (!read_only_ || std::string_view(id) == "Open task");
    }
    request_redraw();
}

void MainWindow::show_reminder_inbox() {
    if (!ctx_.alive() || !flush_pending_edits() || inbox_timer_) return;
    auto dialog = std::make_unique<Dialog>("Reminders");
    dialog->semanticId = "reminderInboxDialog";
    dialog->preferred = {650, 420};
    dialog->body.emplace<Label>("Due and missed reminders stay here until dismissed, snoozed or completed.")
        .wordWrap = true;
    auto& list = dialog->body.emplace<List>();
    list.semanticId = "pendingReminders";
    list.reorderable = false;
    list.flexGrow = 1;
    for (std::string op : {"Open task", "Snooze…", "Dismiss"}) {
        button(dialog->buttonBar, op, op, [this, &list, op, d = dialog.get()] {
            const auto events = pending_reminders();
            auto it = std::ranges::find(events, list.value, reminder_delivery_key);
            if (it == events.end()) return;
            if (op != "Dismiss") d->accept();
            reminder_action(*it, op);
            if (op == "Dismiss") update_inbox(list);
        });
    }
    button(dialog->buttonBar, "close", "Close", [d = dialog.get()] { d->reject(); });
    update_inbox(list);
    if (options_.loop)
        inbox_timer_ = options_.loop->addTimer(1000, true, guarded([this, ref = nuski::WeakRef<List>(list)] {
                                                   ref.invoke([this](auto& l) { update_inbox(l); });
                                               }));
    dialog->keep(dialog->finished.connect(guarded([this](bool) {
        if (inbox_timer_) options_.loop->cancelTimer(std::exchange(inbox_timer_, 0));
    })));
    present(std::move(dialog));
}
void MainWindow::reminder_action(const ScheduledReminder& event, std::string op) {
    if (op == "Open task") {
        select_task(event.task_id);
        set_details_visible(true);
        return;
    }
    if (!writable()) return;
    if (op == "Dismiss") {
        scheduler_.mark_delivered(event);
        settings_.dismissed_reminder_keys.push_back(reminder_delivery_key(event));
        persist_reminders();
        return;
    }
    choose("Snooze reminder",
           {{"10", "10 minutes", {}}, {"60", "1 hour", {}}, {"tomorrow", "Tomorrow at 09:00", {}}},
           [this, event](std::string choice) {
               const auto now = now_utc();
               const auto tomorrow = ZonedDateTime::from_instant(now, zone()).date.add_days(1);
               auto until = choice == "tomorrow" ? ZonedDateTime::from_civil(tomorrow, {9, 0}, zone()).instant
                                                 : now.add_seconds(60 * std::stoi(choice));
               scheduler_.snooze(event, until);
               std::erase(settings_.dismissed_reminder_keys, reminder_delivery_key(event));
               persist_reminders();
               show_reminder_inbox();
           });
}
} // namespace todobench
