// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/mdbase_transfer_wizard.h"

#include "storage/mdbase_export.h"
#include "storage/mdbase_import.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/thread_pool.h>
#include <nuski/core/weak_ref.h>
#include <nuski/desktop/open_external.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/text_controls.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <functional>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace todobench {
namespace {
namespace fs = std::filesystem;
namespace ui = nuski::ui;
using namespace mdbase_transfer;
using nuski::core::JsonValue;
using std::to_string;
using detail::from_utf8;
using detail::path_utf8;
using Strings = std::vector<std::string>;

std::string trimmed(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string formatted_size(std::uint64_t bytes) {
    constexpr const char* units[] = {"B", "KiB", "MiB", "GiB"};
    double value = static_cast<double>(bytes);
    unsigned unit = 0;
    while (value >= 1024 && unit < 3) {
        ++unit;
        value /= 1024;
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(unit ? 1 : 0) << value << ' ' << units[unit];
    return out.str();
}

bool paths_overlap(const fs::path& left, const fs::path& right) {
    auto a = fs::weakly_canonical(fs::absolute(left));
    auto b = fs::weakly_canonical(fs::absolute(right));
    if (!a.has_filename()) a = a.parent_path();
    if (!b.has_filename()) b = b.parent_path();
    const auto [i, j] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
    if (i == a.end() || j == b.end()) return true;
    // Account for case-insensitive filesystems and aliases of an existing ancestor.
    std::error_code ec;
    for (auto p = b.parent_path(); p != p.root_path(); p = p.parent_path()) {
        if (fs::equivalent(a, p, ec)) return true;
    }
    return false;
}

std::string destination_error(const fs::path& source, const fs::path& dest) {
    if (dest.empty()) return "Choose a new destination folder.";
    try {
        if (fs::exists(fs::symlink_status(dest))) return "Destination already exists. Choose a new name.";
        if (paths_overlap(source, dest)) return "Destination must be outside the source folder.";
    } catch (const fs::filesystem_error& e) {
        return "Cannot verify the destination. " + e.code().message();
    }
    return {};
}

std::string diagnostics(const std::vector<TransferDiagnostic>& entries) {
    std::string text;
    for (const auto& d : entries) {
        text += "\n[" + d.code + "] " + d.message;
        if (!d.path.empty()) text += " — " + d.path;
        if (!d.field.empty()) text += " (" + d.field + ")";
    }
    return text;
}

std::string result_text(const std::string& action, const TransferResult& result) {
    std::string text;
    if (result.outcome == TransferOutcome::Succeeded) {
        text = action + " succeeded. " + to_string(result.record_count) + " records and " +
               to_string(result.asset_count) + " attachments\n" + path_utf8(result.destination) +
               "\nReport: " + path_utf8(result.report_path);
    } else if (result.cancelled || result.outcome == TransferOutcome::Cancelled) {
        text = action + " cancelled. No destination was published.";
    } else {
        text = action + " failed. " + result.error;
    }
    return text + diagnostics(result.diagnostics);
}

ui::Label& label(ui::Widget& parent, std::string text = {}) {
    auto& item = parent.emplace<ui::Label>(std::move(text));
    item.wordWrap = true;
    return item;
}

ui::FlexBox& row(ui::Widget& parent) {
    auto& box = parent.emplace<ui::FlexBox>(ui::Direction::Row, 8);
    box.align = ui::Align::Center;
    return box;
}

ui::FlexBox& scroll_content(ui::Widget& parent) {
    auto& area = parent.emplace<ui::ScrollArea>();
    area.flexGrow = 1;
    area.preferred.height = 120;
    return area.emplace<ui::FlexBox>(ui::Direction::Column, 8, 4);
}

void clear(ui::Widget& box) {
    while (!box.children().empty()) box.take(*box.children().back());
}

ui::Button& button(ui::Widget& parent, std::string caption, std::function<void()> action,
                   ui::ButtonVariant variant = ui::ButtonVariant::Tonal) {
    auto& item = parent.emplace<ui::Button>(std::move(caption), variant);
    item.keep(item.clicked.connect(std::move(action)));
    return item;
}

void redraw(ui::UiContext* context) {
    if (context && context->window) context->window->requestFrame();
}

ui::Button& open_folder_button(ui::Widget& buttons, ui::Widget& messages, const fs::path& path) {
    auto& error = label(messages, "Could not open the folder.");
    error.visible = false;
    return button(buttons, "Open Folder", [&path, &error] {
        error.visible = !nuski::desktop::openExternal(path_utf8(path));
    });
}

struct PathInput {
    ui::LineEdit& edit;
    ui::Button& browse;

    PathInput(ui::FlexBox& box, std::string prompt, std::function<void()> choose)
        : edit(box.emplace<ui::LineEdit>()), browse(button(box, "Browse…", std::move(choose))) {
        edit.flexGrow = 1;
        edit.accessibleName = prompt;
        edit.placeholder = std::move(prompt);
    }

    fs::path path() const { return from_utf8(trimmed(edit.text())); }

    void enable(bool enabled, bool can_browse) {
        edit.states.enabled = enabled;
        browse.states.enabled = enabled && can_browse;
    }

    template<class Dialog>
    void bind_keys(Dialog& owner, std::function<void()> submit) {
        edit.keep(edit.enterPressed.connect(std::move(submit)));
        edit.keep(edit.escapePressed.connect(nuski::WeakRef<Dialog>(owner), &Dialog::reject));
    }
};

struct ProgressView {
    ui::Label& status;
    ui::ProgressBar& bar;

    explicit ProgressView(ui::Widget& parent)
        : status(label(parent)), bar(parent.emplace<ui::ProgressBar>()) {}

    void show(std::string phase, std::uint64_t count = 0, std::uint64_t total = 0) {
        bar.visible = true;
        bar.setIndeterminate(!total);
        if (total) {
            phase += "   " + to_string(count) + " / " + to_string(total);
            bar.setProgress(static_cast<float>(count) / static_cast<float>(total));
        }
        status.accessibleName = std::move(phase);
    }

    void stop(std::string message = {}) {
        bar.setIndeterminate(false);
        bar.visible = false;
        status.accessibleName = std::move(message);
    }
};

template<class Dialog>
struct UiDelivery {
    nuski::EventLoop::Poster poster;
    nuski::WeakRef<Dialog> receiver;
    TransferCancellation* cancel;

    TransferProgress progress(std::function<void(std::string, std::uint64_t, std::uint64_t)> show) const {
        using Clock = std::chrono::steady_clock;
        return [delivery = *this, show = std::move(show), last = Clock::time_point{},
                previous = std::string{}](const std::string& phase, std::uint64_t n,
                                           std::uint64_t total) mutable {
            if (delivery.cancel->is_cancelled()) return false;
            const auto now = Clock::now();
            if (phase != previous || now - last >= std::chrono::milliseconds(50)) {
                previous = phase;
                last = now;
                delivery.poster.post(delivery.receiver, [show, phase, n, total](Dialog&) {
                    show(phase, n, total);
                });
            }
            return true;
        };
    }
};

// The lane is destroyed first, so it drains before its cancellation token goes away.
// Only the weakly guarded UI callbacks access the dialog or its State.
template<class Dialog>
struct TransferWorker {
    Dialog& dialog;
    nuski::EventLoop* loop;
    nuski::ThreadPool* dialog_pool;
    TransferCancellation cancellation;
    nuski::SerialLane lane{256, 8U * 1024U * 1024U};

    TransferWorker(Dialog& owner, nuski::EventLoop* events, nuski::ThreadPool* pool)
        : dialog(owner), loop(events), dialog_pool(pool) {}

    bool can_browse() const { return loop && dialog_pool; }

    void browse(std::string title, const fs::path& initial, std::string leaf,
                void (Dialog::*set_path)(const fs::path&)) {
        if (!can_browse()) return;
        nuski::window::FileDialogOptions options;
        options.title = std::move(title);
        options.initialDir = path_utf8(initial);
        (void)nuski::window::selectFolderDialogAsync(
            *dialog_pool, *loop, nuski::WeakRef<Dialog>(dialog), std::move(options),
            [leaf = std::move(leaf), set_path](Dialog& owner, std::optional<std::string> folder) {
                if (!folder || folder->empty()) return;
                auto path = from_utf8(*folder);
                if (!leaf.empty()) path /= leaf;
                (owner.*set_path)(path);
            });
    }

    template<class State, class Work, class Result>
    void run(State& state, Work work, void (State::*finish)(Result),
             TransferCancellation* token = nullptr) {
        // Without an application loop, wait for the lane and dispatch on the calling thread.
        std::optional<nuski::HeadlessEventLoop> local;
        auto& events = loop ? *loop : static_cast<nuski::EventLoop&>(local.emplace());
        UiDelivery<Dialog> ui{events.poster(), nuski::WeakRef<Dialog>(dialog), token ? token : &cancellation};
        auto progress = ui.progress([&state](std::string phase, auto count, auto total) {
            state.show_progress(std::move(phase), count, total);
        });
        auto future = lane.submit([ui, work = std::move(work), progress = std::move(progress),
                                   finish, &state]() mutable {
            Result result;
            try {
                result = work(*ui.cancel, std::move(progress));
            } catch (const std::exception& e) {
                result.error = e.what();
            } catch (...) {
                result.error = "Unexpected transfer error.";
            }
            ui.poster.post(ui.receiver, [finish, &state, result = std::move(result)](Dialog&) mutable {
                (state.*finish)(std::move(result));
            });
        });
        if (local) {
            future.get();
            local->run();
        }
    }
};

struct Inventory {
    std::size_t attachments{}, support_files{}, warnings{};
    std::uint64_t bytes{};
    std::string error;

    void add(const fs::path& root, const fs::directory_entry& entry) {
        std::error_code ec;
        if (!fs::is_regular_file(entry.symlink_status(ec))) {
            if (ec) ++warnings;
            return;
        }
        const auto size = entry.file_size(ec);
        if (ec) {
            ++warnings;
            return;
        }
        bytes += size;
        const auto relative = entry.path().lexically_relative(root);
        const auto name = relative.filename();
        if (std::ranges::find(relative, "assets") != relative.end()) ++attachments;
        else if (name != "task.md" && name != "project.md" && name != "settings.json") ++support_files;
    }
};

Inventory inventory(const fs::path& root, TransferCancellation& cancel) {
    Inventory result;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    if (ec) ++result.warnings;
    while (it != fs::recursive_directory_iterator{} && !cancel.is_cancelled()) {
        result.add(root, *it);
        it.increment(ec);
        if (ec) ++result.warnings;
    }
    return result;
}
} // namespace

struct MdbaseExportDialog::State {
    MdbaseExportDialog& owner;
    fs::path root, published;
    std::size_t warnings;
    ui::Label& summary;
    PathInput destination;
    ProgressView progress;
    ui::Button &cancel, &open, &start;
    bool scanning{true}, exporting{};
    TransferCancellation scan_cancellation;
    TransferWorker<MdbaseExportDialog> worker;

    State(MdbaseExportDialog& dialog, const fs::path& workspace, std::size_t projects,
          std::size_t tasks, std::size_t diagnostics, nuski::EventLoop* loop, nuski::ThreadPool* pool)
        : owner(dialog), root(workspace), warnings(diagnostics),
          summary(label(dialog.body, path_utf8(root) + "\n" + to_string(projects) + " projects, " +
                                     to_string(tasks) + " tasks")),
          destination(row(dialog.body), "New collection folder", [this] {
              worker.browse("Choose parent for new collection", root.parent_path(), "exported-mdbase",
                            &MdbaseExportDialog::set_destination);
          }),
          progress(scroll_content(dialog.body)),
          cancel(button(dialog.buttonBar, "Cancel", [this] {
              if (published.empty()) owner.reject();
              else owner.accept();
          })),
          open(open_folder_button(dialog.buttonBar, dialog.body, published)),
          start(button(dialog.buttonBar, "Export", [this] { owner.start_export(); },
                       ui::ButtonVariant::Primary)),
          worker(dialog, loop, pool) {
        destination.edit.semanticId = "mdbaseExportDestination";
        destination.bind_keys(owner, [this] { owner.start_export(); });
        destination.edit.keep(destination.edit.changed.connect([this](const auto&) { validate(); }));
        progress.stop("Calculating attachment count and source size…");
        validate();
    }

    void validate() {
        owner.closable = !exporting && published.empty();
        destination.enable(!exporting && published.empty(), worker.can_browse());
        open.visible = !published.empty();
        start.visible = published.empty();
        start.states.enabled = false;
        if (exporting || !published.empty()) {
            redraw(owner.contextPtr());
            return;
        }
        const auto error = destination_error(root, destination.path());
        start.states.enabled = error.empty();
        if (!scanning || !destination.edit.text().empty()) progress.stop(error);
        redraw(owner.contextPtr());
    }

    void scanned(Inventory result) {
        scanning = false;
        if (!scan_cancellation.is_cancelled()) {
            summary.accessibleName += "\n" + to_string(result.attachments) + " attachments, " +
                to_string(result.support_files) + " support files, " + formatted_size(result.bytes) +
                " total\nWarnings and diagnostics: " + to_string(warnings + result.warnings);
            if (!result.error.empty()) summary.accessibleName += "\n" + result.error;
        }
        validate();
        redraw(owner.contextPtr());
    }

    void show_progress(std::string phase, std::uint64_t n, std::uint64_t total) {
        if (worker.cancellation.is_cancelled()) return;
        progress.show("Exporting… " + phase, n, total);
        redraw(owner.contextPtr());
    }

    void run() {
        if (exporting || !published.empty()) return;
        validate();
        if (!start.states.enabled) return;
        if (scanning) scan_cancellation.cancel();
        exporting = true;
        validate();
        progress.show("Preparing export…");
        worker.cancellation.cancelled.store(false);
        worker.run(*this, [source = root, dest = destination.path()](auto& token, TransferProgress report) {
            return export_workspace({source, dest, {}, &token, std::move(report)});
        }, &State::finished);
    }

    void finished(TransferResult result) {
        exporting = false;
        if (result.outcome == TransferOutcome::Succeeded) {
            published = result.destination;
            cancel.accessibleName = "Close";
        }
        validate();
        cancel.states.enabled = true;
        progress.stop(result_text("Export", result));
        redraw(owner.contextPtr());
        owner.exportFinished.emit(std::move(result));
    }
};

MdbaseExportDialog::MdbaseExportDialog(const fs::path& workspace_root, std::size_t project_count,
                                       std::size_t task_count, std::size_t diagnostic_count,
                                       nuski::EventLoop* loop, nuski::ThreadPool* dialog_pool)
    : ModalDialog("Export as mdbase"),
      state_(std::make_unique<State>(*this, workspace_root, project_count, task_count,
                                     diagnostic_count, loop, dialog_pool)) {
    preferred = {640, 420};
    state_->worker.run(*state_, [workspace_root](auto& cancel, TransferProgress) {
        return inventory(workspace_root, cancel);
    }, &State::scanned, &state_->scan_cancellation);
}

MdbaseExportDialog::~MdbaseExportDialog() {
    detachLifetime();
    state_->scan_cancellation.cancel();
    state_->worker.cancellation.cancel();
}

void MdbaseExportDialog::set_destination(const fs::path& dest) {
    if (!state_->exporting && state_->published.empty()) state_->destination.edit.setText(path_utf8(dest));
}

void MdbaseExportDialog::start_export() { state_->run(); }
bool MdbaseExportDialog::is_running() const noexcept { return state_->exporting || state_->scanning; }

void MdbaseExportDialog::reject() {
    if (state_->exporting) {
        state_->worker.cancellation.cancel();
        state_->cancel.states.enabled = false;
        state_->progress.show("Cancelling export…");
        redraw(contextPtr());
        return;
    }
    state_->scan_cancellation.cancel();
    if (!state_->published.empty()) {
        ModalDialog::accept();
        return;
    }
    ModalDialog::reject();
}

void MdbaseExportDialog::onDismiss(ui::UiContext& context) {
    state_->scan_cancellation.cancel();
    state_->worker.cancellation.cancel();
    ModalDialog::onDismiss(context);
}

bool MdbaseExportDialog::onKey(const ui::KeyEvent& event, ui::UiContext&) {
    if (!event.pressed) return false;
    if (event.key == ui::Key::Escape) reject();
    else if (event.key != ui::Key::Return) return false;
    else if (state_->published.empty()) start_export();
    else accept();
    return true;
}

// Capture scrim clicks during export or after publication so dismissal uses custom logic.
ui::Widget* MdbaseExportDialog::hitTest(float x, float y) {
    auto* hit = ModalDialog::hitTest(x, y);
    return !hit && visible && (state_->exporting || !state_->published.empty()) ? this : hit;
}

bool MdbaseExportDialog::onPointer(const ui::PointerButtonEvent& event, ui::UiContext&) {
    if (!state_->exporting && event.pressed && !ui::contains(bounds, event.x, event.y)) reject();
    return true;
}

namespace {
enum Page : std::size_t { Source, Records, Review, Progress, Result };

ImportMapping default_import_mapping(const CollectionInspection& inspection) {
    if (inspection.is_own_profile) return make_own_profile_mapping(inspection);
    ImportMapping mapping;
    for (const auto& type : inspection.types) {
        mapping.ensure_type(type.type_name);
        mapping.type_mappings.at(type.type_name).as_task = true;
    }
    mapping.ensure_type("__untyped__");
    auto& untyped = mapping.type_mappings.at("__untyped__");
    untyped.is_untyped_bucket = true;
    untyped.as_task = true;
    return mapping;
}

using Observations = std::map<std::string, JsonValue>;

// Both value maps use the importer's private json_scalar_key implementation.
std::string json_scalar_key(const JsonValue& value) {
    StatusValueMap key;
    key.put_for_json_value(value, "");
    return key.scalar_to_native.begin()->first;
}

struct Values {
    Observations statuses, priorities;
    std::string error;
};

struct Collection {
    TransferSnapshot snapshot;
    CollectionInspection inspection;
    std::uint64_t source_bytes{};

    void observe(const std::string& type, const FieldSelector& field, Observations& out) const {
        if (!field.is_set || field.json_pointer.empty()) return;
        for (const auto& value : observed_field_values(inspection, snapshot, type, field.json_pointer)) {
            if (value.type() != JsonValue::Type::Null) out.emplace(json_scalar_key(value), value);
        }
    }

    Values values(const ImportMapping& mapping, const TransferCancellation& cancel) const {
        Values result;
        for (const auto& [name, type] : mapping.type_mappings) {
            if (cancel.is_cancelled()) break;
            if (!type.selected) continue;
            observe(name, type.status_field, result.statuses);
            if (cancel.is_cancelled()) break;
            observe(name, type.priority_field, result.priorities);
        }
        return result;
    }
};

struct Scan {
    std::shared_ptr<Collection> collection;
    ImportMapping mapping;
    Values values;
    std::string summary, error;
};

Scan inspect(const fs::path& source, TransferCancellation& cancel, TransferProgress progress) {
    Scan scan;
    auto captured = capture_snapshot(source, {{}, {}, &cancel, progress});
    if (!captured.ok || !captured.snapshot) {
        scan.error = "Snapshot failed. " + captured.error + diagnostics(captured.diagnostics);
        return scan;
    }
    if (!progress("Inspecting configuration and records…", 0, 0)) return scan;
    auto collection = std::make_shared<Collection>();
    collection->snapshot = std::move(*captured.snapshot);
    for (const auto& file : collection->snapshot.inventory) collection->source_bytes += file.size;
    auto& info = collection->inspection;
    info = inspect_import_source(collection->snapshot, &cancel);
    const auto blocked = [](const TransferDiagnostic& d) {
        return d.severity == TransferSeverity::Blocking || d.code == "unsupported_version";
    };
    if (!info.valid || std::ranges::any_of(info.diagnostics, blocked)) {
        scan.error = "Correct the collection errors before continuing." + diagnostics(info.diagnostics);
        return scan;
    }
    scan.summary = to_string(info.types.size()) + " types, " + to_string(info.all_record_paths.size()) +
                   " records, timezone " + info.timezone +
                   (info.is_own_profile ? " — TodoBench export v1" : " — foreign collection") +
                   diagnostics(info.diagnostics);
    if (info.types.empty()) scan.summary += "\nNo types found. You can import untyped records or create an empty workspace.";
    scan.mapping = default_import_mapping(info);
    scan.values = collection->values(scan.mapping, cancel);
    scan.collection = std::move(collection);
    return scan;
}

struct Choice {
    std::string caption, value;
};
using Choices = std::vector<Choice>;

ui::FlexBox& field_row(ui::Widget& box, const std::string& name) {
    auto& line = row(box);
    label(line, name).preferred.width = 180;
    return line;
}

void combo(ui::Widget& box, const std::string& name, Choices choices, const std::string& current,
           std::function<void(const std::string&)> changed) {
    Strings captions;
    std::size_t active = 0;
    for (auto& choice : choices) {
        if (choice.value == current) active = captions.size();
        captions.push_back(std::move(choice.caption));
    }
    auto& control = field_row(box, name).emplace<ui::ComboBox>(std::move(captions), active);
    control.accessibleName = name;
    control.flexGrow = 1;
    control.keep(control.changed.connect(
        [choices = std::move(choices), changed = std::move(changed)](std::size_t index) {
            changed(choices.at(index).value);
        }));
}

ui::LineEdit& mapping_edit(MdbaseImportWizard& owner, ui::Widget& box, const std::string& name,
                           const std::string& value) {
    auto& edit = field_row(box, name).emplace<ui::LineEdit>(value);
    edit.accessibleName = name;
    edit.flexGrow = 1;
    edit.keep(edit.escapePressed.connect(nuski::WeakRef<MdbaseImportWizard>(owner),
                                         &MdbaseImportWizard::reject));
    return edit;
}

void relationship_mode(ui::Widget& box, bool project, std::string& mode) {
    Choices items{{project ? "No project" : "No parent", "none"}, {"Markdown link", "link"},
                  {"ID reference", "id_ref"}};
    if (project) items.push_back({"Project name / label", "string_label"});
    combo(box, project ? "Project relationship" : "Parent relationship", std::move(items), mode,
          [&mode](const auto& value) { mode = value; });
}

using BodyFields = std::map<std::string, std::string>;

void type_controls(MdbaseImportWizard& owner, ui::Widget& box, TypeMapping& type,
                   std::size_t count, std::string& body_key) {
    box.emplace<ui::Divider>();
    const auto name = type.is_untyped_bucket ? "Untyped Markdown files" : type.type_name;
    auto& include = box.emplace<ui::CheckBox>("Import " + name + " (" + to_string(count) + ")",
                                              type.selected);
    auto& fields = box.emplace<ui::FlexBox>(ui::Direction::Column, 6);
    fields.visible = type.selected;
    include.keep(include.toggled.connect([&type, &fields](bool selected) {
        fields.visible = type.selected = selected;
    }));
    combo(fields, "Kind", {{"As tasks", "task"}, {"As projects", "project"}},
          type.as_task ? "task" : "project", [&type](const auto& kind) { type.as_task = kind == "task"; });
    const auto selector = [&](const std::string& caption, FieldSelector& field, const char* example) {
        auto& edit = mapping_edit(owner, fields, caption, field.json_pointer);
        edit.placeholder = std::string("JSON Pointer, e.g. ") + example;
        edit.keep(edit.changed.connect([&field](const std::string& input) {
            field.json_pointer = trimmed(input);
            field.is_set = !field.json_pointer.empty();
        }));
    };
    selector("Title / display name", type.title_field, "/summary");
    selector("Source ID", type.id_field, "/id");
    selector("Status", type.status_field, "/state");
    selector("Priority", type.priority_field, "/priority");
    selector("Tags", type.tags_field, "/tags");
    selector("Due date", type.due_field, "/due");
    auto& body = mapping_edit(owner, fields, "Body", body_key);
    body.placeholder = "Key or JSON Pointer (blank keeps Markdown body)";
    body.keep(body.changed.connect([&body_key](const auto& key) { body_key = trimmed(key); }));
    selector("Created time", type.created_field, "/created_at");
    selector("Updated time", type.updated_field, "/updated_at");
    selector("Completed time", type.completed_field, "/completed_at");
    selector("Recurrence", type.recurrence_field, "/recurrence");
    selector("Reminders", type.reminders_field, "/reminders");
    selector("Order", type.order_field, "/order");
    selector("Archived (projects)", type.archived_field, "/archived");
    relationship_mode(fields, true, type.project_mode);
    selector("Project field", type.project_field, "/project");
    relationship_mode(fields, false, type.parent_mode);
    selector("Parent field", type.parent_field, "/parent");
}

void record_controls(ui::Widget& box, const CollectionInspection& info, ImportMapping& mapping) {
    auto& records = box.emplace<ui::FlexBox>(ui::Direction::Column, 4);
    records.semanticId = "mdbaseRecordSelection";
    label(records, "Individual records");
    std::unordered_map<std::string, Strings> memberships;
    for (const auto& [type, paths] : info.type_to_paths) {
        for (const auto& path : paths) memberships[path].push_back(type);
    }
    for (const auto& path : info.all_record_paths) {
        auto& names = memberships[path];
        std::ranges::sort(names);
        std::string types;
        for (const auto& name : names) types += (types.empty() ? "" : ", ") + name;
        auto& check = records.emplace<ui::CheckBox>(path + " — " + (types.empty() ? "Untyped" : types),
                                                   !mapping.excluded_paths.contains(path));
        check.keep(check.toggled.connect([&mapping, path](bool selected) {
            if (selected) mapping.excluded_paths.erase(path);
            else mapping.excluded_paths.insert(path);
        }));
    }
}

template<class ValueMap>
void map_value(ValueMap& map, const JsonValue& value, const std::string& native) {
    if (!native.empty()) {
        map.put_for_json_value(value, native);
        return;
    }
    map.scalar_to_native.erase(json_scalar_key(value));
}

void value_controls(ui::Widget& box, ImportMapping& mapping, const Values& values) {
    clear(box);
    if (!values.error.empty()) label(box, values.error);
    if (values.statuses.empty() && values.priorities.empty()) {
        label(box, "Map a status or priority field, then refresh to see its values.");
    }
    for (const auto& entry : values.statuses) {
        const auto& value = entry.second;
        combo(box, "Status " + entry.first,
              {{"Choose a status", ""}, {"To do", "todo"}, {"In progress", "in_progress"},
               {"Waiting", "waiting"}, {"Done", "done"}, {"Cancelled", "cancelled"}},
              mapping.status_map.lookup(value).value_or(""), [&mapping, value](const auto& native) {
                  map_value(mapping.status_map, value, native);
              });
    }
    for (const auto& entry : values.priorities) {
        const auto& value = entry.second;
        combo(box, "Priority " + entry.first,
              {{"Choose a priority", ""}, {"None", "none"}, {"Low", "low"}, {"Normal", "normal"},
               {"High", "high"}, {"Urgent", "urgent"}},
              mapping.priority_map.lookup(value).value_or(""), [&mapping, value](const auto& native) {
                  map_value(mapping.priority_map, value, native);
              });
    }
}

std::string pointer_token(std::string_view raw) {
    std::string token;
    token.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '~' && i + 1 < raw.size() && (raw[i + 1] == '1' || raw[i + 1] == '0')) {
            token += raw[++i] == '1' ? '/' : '~';
        } else {
            token += raw[i];
        }
    }
    return token;
}

const JsonValue* pointer_step(const JsonValue& value, const std::string& token) {
    if (const auto* object = value.getIf<JsonValue::Object>()) {
        const auto it = object->find(token);
        return it == object->end() ? nullptr : &it->second;
    }
    const auto* array = value.getIf<JsonValue::Array>();
    if (!array) return nullptr;
    std::size_t index{};
    const auto* end = token.data() + token.size();
    const auto parsed = std::from_chars(token.data(), end, index);
    if (parsed.ec != std::errc{} || parsed.ptr != end || index >= array->size()) return nullptr;
    return &(*array)[index];
}

JsonValue body_value(const JsonValue::Object& fields, const std::string& key) {
    // The importer treats "/" as the entire front matter object.
    if (key == "/") return JsonValue(fields);
    const bool pointer = key.starts_with('/');
    std::string_view path(key);
    auto end = pointer ? path.find('/', 1) : path.npos;
    const auto first = fields.find(pointer ? pointer_token(path.substr(1, end - 1)) : key);
    if (first == fields.end()) return {};
    const auto* value = &first->second;
    while (end != path.npos) {
        path.remove_prefix(end + 1);
        end = path.find('/');
        value = pointer_step(*value, pointer_token(path.substr(0, end)));
        if (!value) return {};
    }
    return *value;
}

// TypeMapping leaves Markdown bodies intact. Apply an explicit front matter
// choice to the fixed preview consumed by both review and execute_import.
void map_bodies(TransferPreview& preview, const BodyFields& keys) {
    for (auto& record : preview.records) {
        const auto type = record.source_types.empty() ? "__untyped__" : record.source_types.front();
        const auto key = keys.find(type);
        if (key == keys.end() || key->second.empty()) continue;
        auto field = body_value(record.effective, key->second);
        if (field.type() == JsonValue::Type::Null) continue;
        auto* text = field.getIf<std::string>();
        if (!text) {
            const TransferDiagnostic diagnostic{TransferSeverity::Blocking, "invalid_body",
                "The chosen body field must contain text.", record.source_path, key->second};
            record.blocked = true;
            record.issues.push_back(diagnostic);
            preview.blocking_errors.push_back(diagnostic);
            continue;
        }
        preview.estimated_output_bytes -= record.body.size();
        record.body = std::move(*text);
        preview.estimated_output_bytes += record.body.size();
    }
}

struct RelationshipTargets {
    std::string project, parent;
};
using MappedTargets = std::unordered_map<std::string, RelationshipTargets>;

// Overrides replace the mapped targets in storage previews. Remember the
// originals once per visit to Review, since field edits can change them.
MappedTargets mapped_targets(const Collection& data, const ImportMapping& mapping,
                             const TransferPreview& preview, TransferCancellation& token) {
    const auto* source = &preview;
    TransferPreview original;
    if (!mapping.record_project_overrides.empty() || !mapping.record_parent_overrides.empty()) {
        auto base = mapping;
        base.record_project_overrides.clear();
        base.record_parent_overrides.clear();
        original = build_transfer_preview(data.snapshot, data.inspection, base, &token);
        source = &original;
    }
    MappedTargets targets;
    for (const auto& record : source->records) {
        targets.emplace(record.source_path, RelationshipTargets{record.native_project_choice,
                                                                 record.native_parent_choice});
    }
    return targets;
}

struct ReviewData {
    std::shared_ptr<TransferPreview> preview;
    std::optional<Values> values;
    std::optional<MappedTargets> targets;
    std::string error;
};

std::string preview_summary(const TransferPreview& preview, std::uint64_t source_bytes) {
    return to_string(preview.selected_record_count) + " records → " + to_string(preview.to_task_count) +
           " tasks, " + to_string(preview.to_project_count) + " projects\nEstimated output: " +
           formatted_size(preview.estimated_output_bytes) + "   Source retention: " +
           formatted_size(source_bytes) + "\nBlocking errors: " + to_string(preview.blocking_errors.size()) +
           diagnostics(preview.blocking_errors) + "\nWarnings: " + to_string(preview.warnings.size()) +
           diagnostics(preview.warnings);
}

std::string record_name(const PreviewRecord& record) {
    return record.native_title + " — " + record.source_path;
}

std::string record_summary(const PreviewRecord& record) {
    std::string text = (record.is_task ? "Task · " : "Project · ") + record_name(record);
    if (record.is_task) {
        text += "\n" + record.native_status_native + " / " + record.native_priority_native +
                " / " + record.native_due_iso.value_or("no due date");
    } else {
        text += record.native_archived ? " · Archived" : " · Active";
    }
    for (const auto& note : record.fallback_notes) text += "\nFallback: " + note;
    for (const auto& note : record.inactive_notes) text += "\nInactive: " + note;
    return text;
}

Choices relationship_choices(const TransferPreview& preview, const PreviewRecord& record,
                             bool project, const std::string& selected, const std::string& mapped) {
    const std::string empty = project ? "Inbox" : "No parent";
    Choices items{{"Use mapped value", "__mapped__"}, {empty, ""}};
    std::set<std::string> labels;
    if (project && mapped.starts_with("label:")) labels.insert(mapped);
    for (const auto& candidate : preview.records) {
        if (project && candidate.native_project_choice.starts_with("label:"))
            labels.insert(candidate.native_project_choice);
        if (candidate.native_id == record.native_id) continue;
        if (candidate.is_task != (!project && record.is_task)) continue;
        items.push_back({record_name(candidate), candidate.native_id});
    }
    for (const auto& key : labels) items.push_back({key.substr(6), key});
    const auto found = std::ranges::find(items, mapped, &Choice::value);
    items.front().caption += ": " + (found == items.end() ? mapped : found->caption);
    if (std::ranges::find(items, selected, &Choice::value) == items.end()) {
        items.push_back({"Unavailable override: " + selected, selected});
    }
    return items;
}
} // namespace

struct MdbaseImportWizard::State {
    MdbaseImportWizard& owner;
    ui::StackBox& stack;
    ui::FlexBox& source_page;
    PathInput source;
    ProgressView scan_status;
    ui::FlexBox &records, &types, &values, &individual;
    ui::FlexBox& review;
    PathInput destination;
    ui::Label& validation;
    ui::FlexBox& details;
    ui::Label& summary;
    ui::CheckBox &empty, &fallback, &warnings;
    ui::FlexBox &relationships, &converted;
    ProgressView progress;
    ui::FlexBox& result;
    ui::Label& activity;
    ui::Button &back, &cancel, &next;
    std::shared_ptr<Collection> collection;
    ImportMapping mapping;
    BodyFields body_fields;
    MappedTargets targets;
    std::shared_ptr<TransferPreview> preview;
    fs::path imported_path;
    bool succeeded{}, open_imported_workspace_requested_{};
    bool busy{}, advance_after_scan{}, stale{}, needs_ack{};
    std::size_t selected_record{};
    TransferWorker<MdbaseImportWizard> worker;

    State(MdbaseImportWizard& dialog, nuski::EventLoop* loop, nuski::ThreadPool* pool)
        : owner(dialog), stack(dialog.body.emplace<ui::StackBox>()),
          source_page(stack.emplace<ui::FlexBox>(ui::Direction::Column, 8)),
          source(row(source_page), "Collection folder containing mdbase.yaml (spec 0.3.0)", [this] {
              worker.browse("Choose mdbase collection", source.path(), {}, &MdbaseImportWizard::set_source_path);
          }),
          scan_status(scroll_content(source_page)),
          records(scroll_content(stack)), types(records.emplace<ui::FlexBox>(ui::Direction::Column, 8)),
          values(records.emplace<ui::FlexBox>(ui::Direction::Column, 6)),
          individual(records.emplace<ui::FlexBox>(ui::Direction::Column, 6)),
          review(stack.emplace<ui::FlexBox>(ui::Direction::Column, 8)),
          destination(row(review), "New workspace folder (must not exist)", [this] {
              worker.browse("Choose parent for new workspace", source.path().parent_path(),
                            "imported-workspace", &MdbaseImportWizard::set_destination_path);
          }),
          validation(label(review)), details(scroll_content(review)), summary(label(details)),
          empty(details.emplace<ui::CheckBox>("Create an empty workspace (zero records)")),
          fallback(details.emplace<ui::CheckBox>("Use the filename stem for missing titles")),
          warnings(details.emplace<ui::CheckBox>("I reviewed the warnings and accept the listed fallbacks")),
          relationships(details.emplace<ui::FlexBox>(ui::Direction::Column, 6)),
          converted(details.emplace<ui::FlexBox>(ui::Direction::Column, 6)),
          progress(stack.emplace<ui::FlexBox>(ui::Direction::Column, 12)),
          result(scroll_content(stack)), activity(label(dialog.body)),
          back(button(dialog.buttonBar, "Back", [this] { owner.go_back(); })),
          cancel(button(dialog.buttonBar, "Cancel", [this] { owner.reject(); })),
          next(button(dialog.buttonBar, "Next", [this] { owner.go_next(); }, ui::ButtonVariant::Primary)),
          worker(dialog, loop, pool) {
        stack.flexGrow = 1;
        stack.preferred.height = 400;
        source.edit.semanticId = "mdbaseSourcePath";
        destination.edit.semanticId = "mdbaseImportDestination";
        source.bind_keys(owner, [this] { owner.go_next(); });
        destination.bind_keys(owner, [this] { owner.go_next(); });
        converted.semanticId = "mdbaseRecordReview";
        source.edit.keep(source.edit.changed.connect([this](const auto&) {
            collection.reset();
            preview.reset();
            scan_status.stop();
            update();
        }));
        destination.edit.keep(destination.edit.changed.connect([this](const auto&) { update(); }));
        empty.keep(empty.toggled.connect([this](bool checked) {
            mapping.create_empty_workspace_ack = checked;
            rebuild_preview();
        }));
        fallback.keep(fallback.toggled.connect([this](bool checked) {
            mapping.accept_empty_title_as_filename_stem = checked;
            rebuild_preview();
        }));
        warnings.keep(warnings.toggled.connect([this](bool) { update(); }));
        scan_status.stop("Select the collection folder and choose Next to inspect the records.");
        page(Source);
    }

    void page(Page id) {
        static constexpr const char* titles[] = {"Source", "Records and fields", "Review and destination",
                                                "Progress", "Result"};
        stack.active = id;
        for (std::size_t i = 0; i < stack.children().size(); ++i) stack.children()[i]->visible = i == id;
        owner.heading.accessibleName = "Import from mdbase · " + to_string(id + 1) + " of 5 · " + titles[id];
        activity.accessibleName.clear();
        update();
    }

    bool ready_to_import() {
        const auto error = destination_error(source.path(), destination.path());
        validation.accessibleName = error;
        if (!preview || preview->has_blocking_errors() || !preview->snapshot_still_current) return false;
        if (needs_ack && !warnings.states.checked) {
            if (error.empty()) validation.accessibleName = "Review and accept the listed warnings or fallbacks.";
            return false;
        }
        return error.empty();
    }

    void update() {
        owner.closable = !busy && !(stack.active == Result && succeeded);
        source.enable(!busy, worker.can_browse());
        destination.enable(stack.active == Review, worker.can_browse());
        records.states.enabled = !busy;
        details.visible = !busy;
        back.visible = stack.active == Records || stack.active == Review;
        back.states.enabled = !busy;
        cancel.visible = stack.active != Result;
        cancel.states.enabled = !busy || !worker.cancellation.is_cancelled();
        cancel.accessibleName = busy && stack.active == Source ? "Cancel scan" : "Cancel";
        next.visible = stack.active != Progress;
        next.accessibleName = "Next";
        if (stack.active == Result) next.accessibleName = succeeded ? "Finish" : "Close";
        next.states.enabled = !busy;
        if (stack.active == Source) next.states.enabled = !busy && !source.path().empty();
        if (stack.active == Review) {
            next.accessibleName = "Import";
            next.states.enabled = ready_to_import() && !busy;
        }
        activity.visible = !activity.accessibleName.empty();
        redraw(owner.contextPtr());
    }

    void begin(std::string message = {}) {
        worker.cancellation.cancelled.store(false);
        busy = true;
        activity.accessibleName = std::move(message);
        update();
    }

    void show_progress(std::string phase, std::uint64_t n, std::uint64_t total) {
        if (worker.cancellation.is_cancelled()) return;
        auto& view = stack.active == Source ? scan_status : progress;
        view.show(std::move(phase), n, total);
        redraw(owner.contextPtr());
    }

    void cancel_job() {
        worker.cancellation.cancel();
        if (stack.active == Source) scan_status.show("Cancelling scan…");
        else if (stack.active == Progress) progress.show("Cancelling import…");
        else activity.accessibleName = "Cancelling…";
        update();
    }

    void scan(bool advance) {
        if (busy || stack.active != Source) return;
        collection.reset();
        preview.reset();
        const auto path = source.path();
        std::error_code ec;
        if (path.empty() || !fs::is_directory(path, ec)) {
            scan_status.stop("Collection folder not found or not a directory.");
            update();
            return;
        }
        advance_after_scan = advance;
        scan_status.show("Copying the source collection…");
        begin();
        worker.run(*this, [path](auto& token, TransferProgress report) {
            return inspect(path, token, std::move(report));
        }, &State::scanned);
    }

    void scanned(Scan scan) {
        busy = false;
        if (worker.cancellation.is_cancelled()) {
            scan_status.stop("Source scan cancelled. No destination was created.");
        } else if (!scan.collection) {
            scan_status.stop(std::move(scan.error));
        } else {
            collection = std::move(scan.collection);
            stale = false;
            scan_status.stop(scan.summary);
            build_records(std::move(scan));
            if (advance_after_scan) page(Records);
        }
        update();
    }

    void build_records(Scan scan) {
        clear(types);
        clear(individual);
        body_fields.clear();
        mapping = std::move(scan.mapping);
        empty.states.checked = mapping.create_empty_workspace_ack;
        fallback.states.checked = mapping.accept_empty_title_as_filename_stem;
        label(types, std::move(scan.summary));
        label(types, "Select types to import, map their fields, then refresh status and priority values.");
        const auto& info = collection->inspection;
        for (const auto& type : info.types) {
            type_controls(owner, types, mapping.type_mappings.at(type.type_name), type.record_count,
                          body_fields[type.type_name]);
        }
        type_controls(owner, types, mapping.type_mappings.at("__untyped__"), info.untyped_paths.size(),
                      body_fields["__untyped__"]);
        button(types, "Refresh observed status and priority values", [this] { refresh_values(); });
        value_controls(values, mapping, scan.values);
        record_controls(individual, info, mapping);
    }

    void refresh_values() {
        if (busy || !collection) return;
        begin("Reading observed status and priority values…");
        worker.run(*this, [data = collection, choices = mapping](auto& token, TransferProgress) {
            return data->values(choices, token);
        }, &State::values_ready);
    }

    void values_ready(Values observed) {
        busy = false;
        activity.accessibleName.clear();
        if (worker.cancellation.is_cancelled()) activity.accessibleName = "Refresh cancelled.";
        else value_controls(values, mapping, observed);
        update();
    }

    void rebuild_preview(bool entering_review = false) {
        if (busy || !collection || stack.active != Review) return;
        preview.reset();
        warnings.states.checked = false;
        begin("Building the import preview…");
        worker.run(*this, [data = collection, choices = mapping, keys = body_fields, entering_review](
                               auto& token, TransferProgress) {
            ReviewData review_data;
            auto converted = build_transfer_preview(data->snapshot, data->inspection, choices, &token);
            if (entering_review && !token.is_cancelled())
                review_data.targets = mapped_targets(*data, choices, converted, token);
            map_bodies(converted, keys);
            if (converted.has_unmapped_observed_values)
                review_data.values = data->values(choices, token);
            review_data.preview = std::make_shared<TransferPreview>(std::move(converted));
            return review_data;
        }, &State::review_ready);
    }

    void review_ready(ReviewData data) {
        busy = false;
        activity.accessibleName.clear();
        if (worker.cancellation.is_cancelled() || !data.preview) {
            page(Records);
            activity.accessibleName = data.error.empty() ? "Preview cancelled." : data.error;
            update();
            return;
        }
        preview = std::move(data.preview);
        if (data.targets) targets = std::move(*data.targets);
        stale = !preview->snapshot_still_current;
        if (data.values) value_controls(values, mapping, *data.values);
        summary.accessibleName = preview_summary(*preview, collection->source_bytes);
        if (stale) summary.accessibleName += "\nGo back to Source and scan the collection again.";
        if (preview->has_unmapped_observed_values)
            summary.accessibleName += "\nGo back to Records and map the observed values.";
        needs_ack = !preview->warnings.empty() || std::ranges::any_of(preview->records,
            [](const auto& record) { return !record.fallback_notes.empty(); });
        warnings.visible = needs_ack;
        empty.visible = preview->requires_empty_ack_when_zero;
        show_records();
        update();
    }

    // Only build candidate lists for the record being edited. Keeping a pair
    // of full lists per record would require quadratic space.
    void show_records() {
        clear(relationships);
        clear(converted);
        if (preview->records.empty()) return;
        auto& list = converted.emplace<ui::FlexBox>(ui::Direction::Column, 6);
        Choices names;
        for (const auto& record : preview->records) {
            names.push_back({record_name(record), to_string(names.size())});
            label(list, record_summary(record));
        }
        if (selected_record >= names.size()) selected_record = 0;
        combo(relationships, "Edit relationships", std::move(names), to_string(selected_record),
              [this](const std::string& index) {
                  selected_record = std::stoull(index);
                  edit_relationships();
              });
        relationships.emplace<ui::FlexBox>(ui::Direction::Column, 6);
        edit_relationships();
    }

    void edit_relationships() {
        auto& box = *relationships.children().back();
        clear(box);
        const auto& record = preview->records.at(selected_record);
        if (record.is_task) add_relationship(box, record, true);
        add_relationship(box, record, false);
    }

    void add_relationship(ui::Widget& box, const PreviewRecord& record, bool project) {
        auto& overrides = project ? mapping.record_project_overrides : mapping.record_parent_overrides;
        const auto found = overrides.find(record.source_path);
        const std::string selected = found == overrides.end() ? "__mapped__" : found->second;
        const auto& original = targets[record.source_path];
        const auto& mapped = project ? original.project : original.parent;
        combo(box, project ? "Project" : "Parent",
              relationship_choices(*preview, record, project, selected, mapped),
              selected, [this, &overrides, path = record.source_path](const std::string& value) {
                  if (value == "__mapped__") overrides.erase(path);
                  else overrides[path] = value;
                  rebuild_preview();
              });
    }

    bool run_import() {
        update();
        if (!next.states.enabled || !collection) return false;
        page(Progress);
        progress.show("Checking source and preparing import…");
        begin();
        // execute_import validates snapshot identity and rescans for source
        // changes both before conversion and immediately before publication.
        worker.run(*this, [data = collection, plan = preview, dest = destination.path()](
                               auto& token, TransferProgress report) {
            return execute_import(data->snapshot, *plan, dest, {}, &token, std::move(report));
        }, &State::finished);
        return true;
    }

    void finished(TransferResult transfer) {
        clear(result);
        busy = false;
        progress.stop();
        succeeded = transfer.outcome == TransferOutcome::Succeeded;
        label(result, result_text("Import", transfer));
        if (succeeded) {
            imported_path = transfer.destination;
            button(result, "Open imported workspace", [this] { finish(true); }, ui::ButtonVariant::Primary);
            open_folder_button(result, result, imported_path);
        }
        page(Result);
    }

    void finish(bool open) {
        open_imported_workspace_requested_ = succeeded && open;
        const nuski::WeakRef<MdbaseImportWizard> weak(owner);
        if (succeeded) owner.importCompleted.emit();
        weak.invoke([](auto& dialog) {
            if (dialog.import_succeeded()) dialog.accept();
            else dialog.reject();
        });
    }
};

MdbaseImportWizard::MdbaseImportWizard(nuski::EventLoop* loop, nuski::ThreadPool* dialog_pool)
    : ModalDialog("Import from mdbase"), state_(std::make_unique<State>(*this, loop, dialog_pool)) {
    preferred = {800, 600};
}

MdbaseImportWizard::~MdbaseImportWizard() {
    detachLifetime();
    state_->worker.cancellation.cancel();
}

fs::path MdbaseImportWizard::imported_workspace_path() const { return state_->imported_path; }
bool MdbaseImportWizard::import_succeeded() const { return state_->succeeded; }
bool MdbaseImportWizard::open_imported_workspace_requested() const {
    return state_->open_imported_workspace_requested_;
}
int MdbaseImportWizard::current_page() const noexcept { return static_cast<int>(state_->stack.active); }
bool MdbaseImportWizard::is_running() const noexcept { return state_->busy; }

void MdbaseImportWizard::set_source_path(const fs::path& path) {
    if (current_page() == Source && !is_running()) state_->source.edit.setText(path_utf8(path));
}

void MdbaseImportWizard::scan_source() { state_->scan(false); }

void MdbaseImportWizard::set_destination_path(const fs::path& path) {
    if (state_->stack.active <= Review) state_->destination.edit.setText(path_utf8(path));
}

bool MdbaseImportWizard::go_next() {
    if (is_running()) return false;
    switch (current_page()) {
    case Source:
        if (!state_->collection || state_->stale) {
            state_->scan(true);
            return current_page() == Records;
        }
        state_->page(Records);
        return true;
    case Records:
        state_->selected_record = 0;
        state_->preview.reset();
        state_->page(Review);
        state_->rebuild_preview(true);
        return true;
    case Review:
        return state_->run_import();
    case Result:
        state_->finish(false);
        return true;
    default:
        return false;
    }
}

bool MdbaseImportWizard::go_back() {
    if (is_running()) return false;
    if (current_page() == Review) state_->page(Records);
    else if (current_page() == Records) state_->page(Source);
    else return false;
    return true;
}

void MdbaseImportWizard::reject() {
    if (is_running()) state_->cancel_job();
    else if (current_page() == Result && state_->succeeded) state_->finish(false);
    else {
        state_->worker.cancellation.cancel();
        ModalDialog::reject();
    }
}

void MdbaseImportWizard::onDismiss(ui::UiContext& context) {
    state_->worker.cancellation.cancel();
    ModalDialog::onDismiss(context);
}

bool MdbaseImportWizard::onKey(const ui::KeyEvent& event, ui::UiContext&) {
    if (!event.pressed) return false;
    if (event.key == ui::Key::Escape) reject();
    else if (event.key == ui::Key::Return) go_next();
    else return false;
    return true;
}

ui::Widget* MdbaseImportWizard::hitTest(float x, float y) {
    auto* hit = ModalDialog::hitTest(x, y);
    const bool intercept_scrim = is_running() || (current_page() == Result && state_->succeeded);
    return !hit && visible && intercept_scrim ? this : hit;
}

bool MdbaseImportWizard::onPointer(const ui::PointerButtonEvent& event, ui::UiContext&) {
    if (!is_running() && event.pressed && !ui::contains(bounds, event.x, event.y)) reject();
    return true;
}

} // namespace todobench
