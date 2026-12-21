// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/main_window.h"
#include "app/calendar_picker.h"
#include "app/icons.h"
#include "app/startup_diagnostics.h"
#include "app/task_schedule_editor.h"
#include "app/theme.h"
#include "storage/machine_state.h"

#include <nuski/core/unicode_norm.h>
#include <nuski/desktop/open_external.h>
#include <algorithm>
#include <array>
#include <map>
#include <sstream>

namespace todobench {
namespace ui = nuski::ui;
namespace win = nuski::window;
namespace {
using ui::Direction;
using win::Key;
const std::vector<std::string> statuses{"To do", "In progress", "Waiting", "Done", "Cancelled"};
const std::vector<std::string> priorities{"None", "Low", "Normal", "High", "Urgent"};
const std::array<const char*, 6> sorts{"Manual", "Title", "Priority", "Due date", "Created", "Updated"};
const std::array<const char*, 6> columns{"Task", "Status", "Priority", "Due", "Tags", "Project"};

class MenuButton final : public ui::Button {
  public:
    explicit MenuButton(std::string label) : Button(std::move(label), ui::ButtonVariant::Ghost) {
        keep(clicked.connect([this] { openRequested.emit(false); }));
    }

    bool onKey(const ui::KeyEvent& event, ui::UiContext&) override {
        if (!interactive() || !event.pressed || (event.key != Key::Return && event.key != Key::Space)) return false;
        if (!event.repeat) openRequested.emit(true);
        return true;
    }

    nuski::Signal<bool> openRequested;
};

Key parse_key(const std::string& name) {
    static const std::map<std::string, Key> keys{
        {"space", Key::Space},   {"delete", Key::Delete}, {"del", Key::Delete},
        {"return", Key::Return}, {"enter", Key::Return},  {"backspace", Key::Backspace},
        {"tab", Key::Tab},       {"home", Key::Home},     {"end", Key::End},
        {"left", Key::Left},     {"right", Key::Right},   {"up", Key::Up},
        {"down", Key::Down},     {"pageup", Key::PageUp}, {"pagedown", Key::PageDown},
        {"escape", Key::Escape}};
    if (keys.contains(name)) return keys.at(name);
    if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z')
        return static_cast<Key>(int(Key::A) + name[0] - 'a');
    if (name.size() == 1 && name[0] >= '0' && name[0] <= '9')
        return static_cast<Key>(int(Key::Digit0) + name[0] - '0');
    for (int i = 0; i < 12; ++i)
        if (name == "f" + std::to_string(i + 1)) return static_cast<Key>(int(Key::F1) + i);
    return Key::Unknown;
}
void shortcut(ui::Action& a, const std::string& binding) {
    a.shortcutHint = binding;
    a.key = Key::Unknown;
    a.mods = win::ModNone;
    std::istringstream parts(nuski::core::toLower(binding));
    for (std::string part; std::getline(parts, part, '+');) {
        if (part == "ctrl")
            a.mods |= win::ModCtrl;
        else if (part == "shift")
            a.mods |= win::ModShift;
        else if (part == "alt")
            a.mods |= win::ModAlt;
        else if (part == "meta" || part == "super")
            a.mods |= win::ModSuper;
        else
            a.key = parse_key(part);
    }
}
std::string markdown_link(std::string path) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out = "[Attachment](";
    for (unsigned char c : path) {
        if (std::isalnum(c) || std::string_view("/-_.~").find(c) != std::string_view::npos)
            out += c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out + ")";
}
} // namespace

// Dynamic menus share a header so Nuski replaces the whole submenu chain and
// restores the original focus when the last menu closes.
class MainWindow::MainMenuBar final : public ui::MenuBar {
  public:
    using ui::MenuBar::MenuBar;

    bool onMove(const ui::PointerMoveEvent& event, ui::UiContext&) override {
        if (!std::ranges::any_of(children(), [](const auto& b) { return b->states.expanded; })) return false;
        return switch_at(event.x, event.y);
    }

    bool onPointer(const ui::PointerButtonEvent& event, ui::UiContext&) override {
        return event.pressed && event.button == win::MouseButton::Left && switch_at(event.x, event.y);
    }

    void connect_menu(ui::PopupMenu& menu, ui::Button& heading) {
        heading.states.expanded = true;
        menu.keep(menu.dismissed.connect(nuski::WeakRef<ui::Button>(heading),
                                         [](ui::Button& b) { b.states.expanded = false; }));
        menu.keep(menu.crossed.connect(nuski::WeakRef<MainMenuBar>(*this),
                                       [](MainMenuBar& bar, int direction) { bar.cross(direction); }));
    }

  private:
    bool switch_at(float x, float y) {
        auto* button = dynamic_cast<MenuButton*>(hitTest(x, y));
        if (!button || !button->interactive() || button->states.expanded) return false;
        button->openRequested.emit(false);
        return true;
    }

    void cross(int direction) {
        const auto count = children().size();
        for (size_t i = 0; i < count; ++i) {
            if (!children()[i]->states.expanded) continue;
            const auto next = (i + (direction > 0 ? 1 : count - 1)) % count;
            auto* button = dynamic_cast<MenuButton*>(children()[next].get());
            if (button && button->interactive()) button->openRequested.emit(true);
            return;
        }
    }
};

void MainWindow::add_action(std::string id, std::string label, Callback fn, std::string hint) {
    ui::Action a;
    a.id = id;
    a.label = std::move(label);
    shortcut(a, hint);
    a.trigger = guarded([this, id, fn = std::move(fn)] {
        if (id == "edit.find" || id == "task.save" || flush_pending_edits()) fn();
    });
    actions_.registerAction(std::move(a));
}

void MainWindow::create_actions() {
    add_action("workspace.new", "New Workspace", [this] { show_onboarding(true); });
    add_action("workspace.open", "Open Workspace", [this] { choose_workspace(); }, "Ctrl+O");
    add_action("workspace.refresh", "Refresh", [this] { handle_external_change(); });
    add_action("workspace.folder", "Open Folder",
               [this] { nuski::desktop::openExternal(snapshot().root_path); });
    add_action("workspace.export", "Export Workspace (.7z)…", [this] { archive(false); });
    add_action("workspace.import", "Import Workspace (.7z)…", [this] { archive(true); });
    add_action("mdbase.export", "Export as mdbase…", [this] { export_as_mdbase(); });
    add_action("mdbase.import", "Import from mdbase…", [this] { import_from_mdbase(); });
    add_action("app.quit", "Quit", [this] { quit_application(); }, "Ctrl+Q");
    add_action("workspace.undo", "Undo", [this] { undo_workspace(); }, "Ctrl+Z");
    add_action("workspace.redo", "Redo", [this] { undo_workspace(true); }, "Ctrl+Y");
    add_action(
        "edit.find", "Find",
        [this] {
            if (editor_->has_note_focus())
                editor_->find_in_notes();
            else
                ctx_.invoke([this](auto& c) {
                    c.focus(filter_edit_);
                    filter_edit_->select(0, filter_edit_->text().size());
                });
        },
        "Ctrl+F");
    add_action("settings", "Settings…", [this] { open_settings(); });
    add_action("view.open", "New View Tab…", [this] { new_tab(); });
    add_action("view.close", "Close View Tab", [this] { close_tab(settings_.active_view_tab); });
    add_action("view.clear", "Clear Filters", [this] { clear_filter(); });
    add_action("view.current", "Show Current Task", [this] { show_current(); });
    add_action("view.details", "Toggle details", [this] { set_details_visible(!settings_.details_visible); });
    add_action("task.create", "New Task…",
               [this] { prompt("New task", "", [this](auto title) { create_task_with_title(title); }); });
    add_action("task.new_subtask", "New Subtask…",
               [this] { prompt("New subtask", "", [this](auto title) { create_subtask_with_title(title); }); });
    add_action("task.duplicate", "Duplicate Task", [this] { duplicate_current_task(); });
    add_action("task.move", "Move task…", [this] { project_action("Move task"); });
    add_action("task.complete", "Complete / Reopen", [this] { toggle_current_completion(); });
    add_action("task.stop", "Complete and stop repeating", [this] { complete(true); });
    add_action("task.wait", "Set Selected to Waiting", [this] { bulk("status", int(TaskStatus::Waiting)); });
    add_action("task.save", "Save Task", [this] { save_current_task(); }, "Ctrl+S");
    add_action("task.trash", "Move to Trash", [this] { trash_current_task(); });
    add_action("task.restore", "Restore from Trash…", [this] { restore_task(); });
    add_action("task.attach", "Add Attachment…", [this] { import_attachment(); });
    add_action("task.reminders", "Reminders…", [this] { show_reminder_inbox(); });
    add_action("task.snooze", "Snooze Reminder…", [this] { show_reminder_inbox(); });
    add_action("project.create", "New Project…", [this] { project_action("New project"); }, "Ctrl+Shift+N");
    add_action("project.rename", "Rename Project…", [this] { project_action("Rename project"); });
    add_action("project.archive", "Archive Project…", [this] { project_action("Archive project"); });
    add_action("project.restore", "Archived Projects…", [this] { project_action("Restore project"); });
    add_action("help.start", "Getting started…", [this] { show_onboarding(); });
    add_action("help.diagnostics", "Application Diagnostics…",
               [this] { message("Application Diagnostics", application_diagnostics()); });
    add_action("workspace.diagnostics", "Workspace Diagnostics…", [this] { show_diagnostics(); });
    add_action("help.about", "About TodoBench", [this] {
        message("About TodoBench",
                "TodoBench " TODOBENCH_VERSION
                "\nNative Markdown workspace task manager built with Nuski.\n\nCopyright © 2026 Aleksandr "
                "Oreshkin.\nTodoBench is licensed under GPL-3.0-or-later. The combined distribution with "
                "Nuski is licensed under GPL-3.0-only. You may redistribute and modify this software. "
                "This program comes with absolutely no warranty.\n\n"
                "Unicode data © 2004-2023 Unicode, Inc. and © 2024 Unicode, Inc. (Unicode-3.0).\n"
                "See THIRD_PARTY_NOTICES.md and licenses/Unicode-3.0.txt.");
    });
}

void MainWindow::bind_keys() {
    auto bindings =
        settings_.keyboard_preset == "total_commander" ? total_commander_bindings() : browser_bindings();
    bindings.insert(bindings.end(), settings_.keyboard_overrides.begin(), settings_.keyboard_overrides.end());
    ctx_.invoke([this](auto& c) {
        for (const auto& a : actions_.all())
            if (a.key != Key::Unknown) c.shortcut(a.key, a.mods, {});
    });
    for (const auto& b : bindings)
        if (auto* a = actions_.find(b.command_id)) shortcut(*a, b.shortcut);
    tree_->set_completion_key_enabled(false);
    ctx_.invoke([this](auto& c) {
        c.shortcut(Key::Z, win::ModCtrl | win::ModShift, guarded([this] { trigger_action("workspace.redo"); }));
        actions_.bindShortcuts(c);
    });
}

bool MainWindow::onKey(const ui::KeyEvent& event, ui::UiContext& c) {
    if (top()) return OverlayStack::onKey(event, c);
    if (!event.pressed) return false;
    const bool redo = event.mods == (win::ModCtrl | win::ModShift) && event.key == Key::Z;
    if (redo || (event.mods == win::ModCtrl && (event.key == Key::Z || event.key == Key::Y))) {
        if (dynamic_cast<ui::LineEdit*>(c.focused()) || editor_->has_note_focus()) return true;
    }
    if (event.mods == win::ModNone && (event.key == Key::Space || event.key == Key::Delete)) {
        return event.repeat || c.focused() != tree_;
    }
    return false;
}

bool MainWindow::trigger_action(std::string_view id) {
    return actions_.trigger(id);
}

void MainWindow::update_actions() {
    const bool edit = writable() && current();
    for (auto id : {"task.complete", "task.new_subtask", "task.duplicate", "task.move", "task.trash",
                    "task.save", "task.attach"})
        actions_.setEnabled(id, edit);
    for (auto id : {"task.create", "task.restore", "project.create", "project.rename", "project.archive",
                    "project.restore", "settings"})
        actions_.setEnabled(id, writable());
    for (auto id : {"workspace.refresh", "workspace.folder", "workspace.diagnostics",
                    "view.open", "task.reminders", "task.snooze"})
        actions_.setEnabled(id, workspace_ready_);
    const auto label_with = [](std::string_view prefix, const std::string& suffix) {
        return suffix.empty() ? std::string(prefix) : std::string(prefix) + " " + suffix;
    };
    const bool note_dirty = editor_ != nullptr && editor_->is_dirty();
    actions_.setEnabled("workspace.export", workspace_ready_ && !transfer_active_);
    actions_.setEnabled("workspace.import", !transfer_active_);
    actions_.setEnabled("task.stop", edit && recurrence_enabled(recurrence_));
    actions_.setEnabled("task.wait", writable() && !tree_->selected_task_ids().empty());
    actions_.setEnabled("view.current", outside_->visible);
    actions_.setEnabled("view.close", settings_.active_view_tab != 0);
    actions_.setEnabled("workspace.undo", controller_.can_undo() || dirty_ || note_dirty);
    actions_.setEnabled("workspace.redo", controller_.can_redo());
    actions_.find("workspace.undo")->label = label_with("Undo", controller_.undo_label());
    actions_.find("workspace.redo")->label = label_with("Redo", controller_.redo_label());
    actions_.setEnabled("mdbase.export", workspace_ready_ && !transfer_active_);
    actions_.setEnabled("mdbase.import", !transfer_active_);
    title_->readOnly = !edit;
    editor_->set_editable(edit);
    for (Widget* w : std::initializer_list<Widget*>{priority_, status_, complete_button_, tags_button_,
                                                    due_button_, repeat_button_, reminder_button_})
        w->states.enabled = edit;
    for (auto id : {"task.create", "task.attach", "task.new_subtask"})
        find(id)->states.enabled = actions_.find(id)->enabled;
}

MainWindow::Button& MainWindow::button(Widget& parent, std::string id, std::string label, Callback callback) {
    auto& b = parent.emplace<Button>(std::move(label));
    b.semanticId = std::move(id);
    b.keep(b.clicked.connect(guarded(std::move(callback))));
    return b;
}
MainWindow::Button& MainWindow::menu_button(Widget& parent, std::string id, std::string label,
                                            Populate populate) {
    auto& b = parent.emplace<MenuButton>(std::move(label));
    b.semanticId = std::move(id);
    b.keep(b.openRequested.connect(guarded([this, &b, populate = std::move(populate)](bool keyboard) {
        popup(b.bounds, populate, keyboard, b.parent() == menu_bar_ ? &b : nullptr);
    })));
    return b;
}
void MainWindow::popup(nuski::gfx::RectF anchor, Populate populate, bool keyboard, Button* heading) {
    ctx_.invoke([&](auto& c) {
        auto menu = std::make_unique<Menu>();
        menu->semanticId = "popup";
        populate(*menu);
        if (keyboard) menu->highlightFirst();
        nuski::WeakRef<Widget> header;
        if (heading && menu_bar_) header = nuski::WeakRef<Widget>(*menu_bar_);
        auto& pushed = static_cast<Menu&>(push(std::move(menu), c, anchor, header));
        if (heading && menu_bar_) menu_bar_->connect_menu(pushed, *heading);
    });
}
void MainWindow::item(Menu& menu, std::string label, Callback callback, std::optional<bool> checked) {
    auto id = menu.semanticId + "/" + std::to_string(menu.children().size());
    menu.addItem(id, std::move(label), checked.has_value(), checked.value_or(false));
    menu.keep(menu.triggered.connect(guarded([this, id, callback](std::string key) {
        if (key == id && flush_pending_edits()) callback();
    })));
}
void MainWindow::menu_actions(Menu& menu, std::initializer_list<const char*> ids) {
    for (auto id : ids) {
        const auto& a = *actions_.find(id);
        auto& entry = menu.addItem(a.id, a.label, false, false, a.shortcutHint);
        entry.states.enabled = a.enabled;
        entry.keep(menu.triggered.connect(guarded([this, id](std::string key) {
            if (key == id) trigger_action(key);
        })));
    }
}

void MainWindow::main_menu(Menu& m, const std::string& name) {
    if (name == "File") {
        menu_actions(m, {"workspace.new", "workspace.open"});
        m.addSubmenu("recent", "Open Recent", [this](Menu& recent) {
            const auto paths = recent_workspaces();
            if (paths.empty()) recent.addItem("empty", "No recent workspaces").states.enabled = false;
            for (const auto& path : paths)
                item(recent, path.string(), [this, path] { open_workspace(path); });
        });
        menu_actions(m, {"workspace.refresh", "workspace.folder", "workspace.export", "workspace.import",
                         "mdbase.export", "mdbase.import", "app.quit"});
    } else if (name == "Edit")
        menu_actions(m, {"workspace.undo", "workspace.redo", "edit.find", "settings"});
    else if (name == "View")
        view_menu(m);
    else if (name == "Task")
        task_menu(m);
    else if (name == "Project")
        menu_actions(m, {"project.create", "project.rename", "project.archive", "project.restore"});
    else
        menu_actions(m, {"help.start", "help.diagnostics", "workspace.diagnostics", "help.about"});
}
void MainWindow::task_menu(Menu& m) {
    menu_actions(m, {"task.create", "task.new_subtask", "task.complete", "task.stop"});
    m.addSubmenu("status", "Change status", [this](Menu& menu) {
         for (size_t i = 0; i < statuses.size(); ++i) {
             const auto s = static_cast<TaskStatus>(i);
             item(
                 menu, statuses[i], [this, s] { change_current_status(s); },
                 current() && current()->status == s);
         }
     }).states.enabled = current() && writable();
    menu_actions(m, {"task.duplicate", "task.move", "task.attach", "task.save", "task.trash", "task.restore"});
    m.addSubmenu("bulk", "Change selected tasks", [this](auto& sub) { bulk_menu(sub); }).states.enabled =
        actions_.find("task.wait")->enabled;
    menu_actions(m, {"task.wait", "task.reminders", "task.snooze"});
    item(m, "Show details", [this] { set_details_visible(true); });
}
void MainWindow::bulk_menu(Menu& menu) {
    menu.addSubmenu("status", "Status", [this](Menu& m) {
        for (size_t i = 0; i < statuses.size(); ++i)
            item(m, statuses[i], [this, i] { bulk("status", i); });
    });
    menu.addSubmenu("priority", "Priority", [this](Menu& m) {
        for (size_t i = 0; i < priorities.size(); ++i)
            item(m, priorities[i], [this, i] { bulk("priority", i); });
    });
    item(menu, "Move to Trash…", [this] { bulk("trash", 0); });
}

void MainWindow::tab_item(Menu& m, OpenViewTab tab, bool match_presentation) {
    const bool open = find_tab(tab, match_presentation) < settings_.open_view_tabs.size();
    item(m, tab.name, [this, tab, match_presentation] { open_tab(tab, match_presentation); }, open);
}
void MainWindow::daily_views(Menu& m) {
    for (std::string name : {"Today", "Overdue", "Upcoming"})
        tab_item(m, {name,
                     "due:" + nuski::core::toLower(name) + " status:todo,in_progress,waiting",
                     TaskSort::Due,
                     {},
                     0,
                     false});
}
void MainWindow::view_menu(Menu& m) {
    daily_views(m);
    menu_actions(m, {"view.open", "view.close"});
    m.addSubmenu("saved", "Saved Views", [this](Menu& s) {
        for (std::string op : {"Save current view", "Open saved view", "Delete saved view"})
            item(s, op + "…", [this, op] { saved_view(op); });
    });
    m.addSubmenu("sort", "Sort", [this](Menu& s) { sort_menu(s); });
    m.addSubmenu("layout", "Task layout", [this](Menu& s) {
        for (std::string layout : {"List", "Table"})
            item(
                s, layout, [this, layout] { set_task_layout(nuski::core::toLower(layout)); },
                active().layout == nuski::core::toLower(layout));
    });
    m.addSubmenu("columns", "Table columns", [this](Menu& s) { columns_menu(s); });
    m.addSubmenu("keyboard", "Keyboard preset", [this](Menu& s) {
        item(s, "Browser", [this] { set_keyboard_preset("browser"); }, settings_.keyboard_preset == "browser");
        item(
            s, "Total Commander", [this] { set_keyboard_preset("total_commander"); },
            settings_.keyboard_preset == "total_commander");
    });
    m.addSubmenu("appearance", "Appearance", [this](Menu& s) { appearance_menu(s); });
    menu_actions(m, {"view.clear", "view.current", "view.details"});
    item(
        m, "Show toolbar",
        [this] {
            settings_.toolbar_visible = !settings_.toolbar_visible;
            update_layout();
            persist_settings();
        },
        settings_.toolbar_visible);
    item(m, "Reset Formatting Rules", [this] {
        settings_.formatting_rules = default_formatting_rules();
        persist_settings();
        refresh_view();
    });
}

void MainWindow::appearance_menu(Menu& m) {
    for (const auto& preset : theme_presets())
        item(m, preset.label, [this, id = preset.id] { set_theme(id); }, preset.id == settings_.theme);
    item(m, "Customize theme…", [this] {
        if (writable()) open_settings(true);
        else message("Customize theme", "Open a writable workspace to save custom theme colors.");
    });
    item(m, "Comfortable density", [this] { set_density("comfortable"); }, settings_.density == "comfortable");
    item(m, "Compact density", [this] { set_density("compact"); }, settings_.density == "compact");
}
void MainWindow::sort_menu(Menu& m) {
    for (size_t i = 0; i < sorts.size(); ++i) {
        const auto s = static_cast<TaskSort>(i);
        item(m, sorts[i], [this, s] { set_sort(s); }, active().sort == s);
    }
}
void MainWindow::columns_menu(Menu& m) {
    for (int i = 1; i < TaskTreeView::kColumnCount; ++i) {
        item(
            m, columns[i],
            [this, i] {
                auto& hidden = active().hidden_columns;
                if (!std::erase(hidden, i)) hidden.push_back(i);
                update_layout();
                persist_settings();
            },
            std::ranges::find(active().hidden_columns, i) == active().hidden_columns.end());
    }
}
void MainWindow::tab_menu(Menu& m) {
    if (!workspace_ready_) {
        m.addItem("empty", "Open a workspace to see its projects").states.enabled = false;
        return;
    }
    sync_tab();
    tab_item(m, {"All Tasks", {}, TaskSort::Manual, {}, 0, true});
    daily_views(m);
    for (const auto& p : projects())
        tab_item(m, {p.title, "project:" + p.key, TaskSort::Manual, {}, 0, false});
    for (const auto& v : settings_.saved_views)
        tab_item(m, from_saved(v), true);
    menu_actions(m, {"view.open"});
}

void MainWindow::create_layout() {
    auto& base = emplace<Box>(Direction::Column, 2);
    menu_bar_ = &base.emplace<MainMenuBar>(&actions_);
    menu_bar_->flexShrink = 0;
    for (std::string name : {"File", "Edit", "View", "Task", "Project", "Help"}) {
        auto& item =
            menu_button(*menu_bar_, "menu" + name, name, [this, name](Menu& m) { main_menu(m, name); });
        item.minSize.height = 28.f;
    }
    toolbar_ = &base.emplace<ui::ToolBar>(&actions_);
    toolbar_->semanticId = "TaskActions";
    toolbar_->flexShrink = 0;
    toolbar_->minSize.height = 36.f;
    for (auto [id, icon] :
         std::initializer_list<std::pair<std::string, std::string>>{{"workspace.new", "folder-plus"},
                                                                    {"workspace.open", "folder-open"},
                                                                    {"workspace.refresh", "refresh-cw"},
                                                                    {"workspace.folder", "folder-open"}}) {
        auto& b = toolbar_->addAction(id);
        b.preferred = {0.f, 30.f};
        b.minSize.height = 28.f;
        b.showTextBesideIcon = true;
        apply_tool_button_icon(b, icon);
    }
    splitter_ = &base.emplace<ui::Splitter>(Direction::Row, 0.45f);
    splitter_->flexGrow = 1;
    splitter_->minFirst = 300;
    splitter_->minSecond = 360;
    pane_ = &splitter_->emplace<Box>(Direction::Column, 7, 8);
    pane_->semanticId = "taskPane";
    build_tasks(*pane_);
    details_ = &splitter_->emplace<ui::StackBox>();
    details_->semanticId = "detailStack";
    auto& empty = details_->emplace<Box>(Direction::Column, 12, 24);
    empty.justify = ui::Justify::Center;
    empty.align = ui::Align::Center;
    empty_detail_ = &empty.emplace<Label>();
    empty_detail_->semanticId = "emptyDetailMessage";
    empty_detail_->wordWrap = true;
    button(empty, "getStartedButton", "Get started…", [this] { show_onboarding(); });
    detail_ = &details_->emplace<Box>(Direction::Column, 7, 10);
    build_detail(*detail_);
    function_keys_ = &base.emplace<Box>(Direction::Row, 5);
    for (const auto& entry :
         std::initializer_list<std::pair<std::string, std::string>>{{"workspace.refresh", "F2 Refresh"},
                                                                    {"task.create", "Shift+F4 New task"},
                                                                    {"task.duplicate", "F5 Duplicate"},
                                                                    {"task.move", "F6 Move"},
                                                                    {"task.trash", "F8 Trash"}}) {
        const auto& id = entry.first;
        const auto& label = entry.second;
        auto& key = button(*function_keys_, "function/" + id, label, [this, id] { trigger_action(id); });
        key.flexGrow = 1;
        key.states.enabled = actions_.find(id)->enabled;
        key.keep(actions_.actionChanged.connect([this, id, &key](const std::string& changed) {
            if (id == changed) key.states.enabled = actions_.find(id)->enabled;
        }));
    }
    status_bar_ = &base.emplace<ui::StatusBar>();
}

void MainWindow::build_tasks(Box& pane) {
    auto& tabrow = pane.emplace<Box>(Direction::Row, 4);
    tabrow.flexShrink = 0;
    tabs_ = &tabrow.emplace<ui::TabBar>();
    tabs_->semanticId = "workspaceTabs";
    tabs_->flexGrow = 1;
    keep(tabs_->changed.connect([this](std::string) { switch_tab(tabs_->currentIndex()); }));
    keep(tabs_->closeRequested.connect([this](std::string key) { close_tab(std::stoul(key)); }));
    menu_button(tabrow, "openTabButton", "Open tab…", [this](Menu& m) { tab_menu(m); });
    auto& bar = pane.emplace<Box>(Direction::Row, 3);
    bar.semanticId = "activeViewActions";
    bar.flexShrink = 0;
    bar.wrap = true;
    button(bar, "task.create", "Add task", [this] { trigger_action("task.create"); }).variant =
        ui::ButtonVariant::Primary;
    button(bar, "filterButton", "Filter", [this] { ctx_.invoke([this](auto& c) { c.focus(filter_edit_); }); });
    menu_button(bar, "sortButton", "Sort", [this](Menu& m) { sort_menu(m); });
    list_button_ = &button(bar, "listLayout", "List", [this] { set_task_layout("list"); });
    table_button_ = &button(bar, "tableLayout", "Table", [this] { set_task_layout("table"); });
    columns_ = &menu_button(bar, "tableColumnsButton", "Columns", [this](Menu& m) { columns_menu(m); });
    details_button_ =
        &button(bar, "toggleDetailsButton", "Details", [this] { trigger_action("view.details"); });
    auto& row = pane.emplace<Box>(Direction::Row, 4);
    row.flexShrink = 0;
    filter_edit_ = &row.emplace<ui::LineEdit>();
    filter_edit_->semanticId = "taskFilter";
    filter_edit_->flexGrow = 1;
    filter_edit_->placeholder = "Filter by title, tag, project or due date";
    keep(filter_edit_->changed.connect([this](std::string s) { update_filter(std::move(s), false); }));
    button(row, "clearFilter", "Clear", [this] { clear_filter(); });
    filter_error_ = &pane.emplace<Label>();
    filter_error_->flexShrink = 0;
    filter_error_->visible = false;
    chips_ = &pane.emplace<Box>(Direction::Row, 4);
    chips_->flexShrink = 0;
    chips_->wrap = true;
    outside_ = &pane.emplace<Label>("Current task is outside this view. Use View → Show Current Task.");
    outside_->flexShrink = 0;
    outside_->wordWrap = true;
    selection_ = &pane.emplace<Box>(Direction::Row, 4);
    selection_->semanticId = "selectionBar";
    selection_->flexShrink = 0;
    count_ = &selection_->emplace<Label>();
    count_->flexGrow = 1;
    menu_button(*selection_, "bulk", "Change selected…", [this](Menu& m) { bulk_menu(m); });
    button(*selection_, "clearSelection", "Clear selection", [this] { tree_->clear_selection(); });
    empty_ = &pane.emplace<Label>();
    empty_->semanticId = "emptyTaskList";
    empty_->flexShrink = 0;
    tree_ = &pane.emplace<TaskTreeView>();
    tree_->semanticId = "taskTree";
    tree_->flexGrow = 1;
    wire_tree();
}
void MainWindow::wire_tree() {
    keep(tree_->selectionChanged.connect([this] {
        if (rebuilding_) return;
        const auto id = tree_->current_task_id();
        if (!id.empty()) select_task(id);
        update_selection();
    }));
    keep(tree_->completionRequested.connect([this](std::string id) {
        select_task(id);
        if (id == current_task_id_) toggle_current_completion();
    }));
    keep(tree_->detailsRequested.connect([this](std::string id) {
        select_task(id);
        set_details_visible(true);
    }));
    keep(tree_->menuRequested.connect([this](std::string id, auto rect) {
        select_task(id);
        if (current_task_id_ != id) return;
        ctx_.invoke([&](auto& ctx) { popup(rect, [this](Menu& m) { task_menu(m); }, ctx.focusVisible()); });
    }));
    keep(tree_->expansionChanged.connect([this](std::string id, bool expanded) {
        if (!rebuilding_) record_expansion(id, expanded);
    }));
    tree_->drop_handler = [this](auto source, auto target, auto pos) { return drop_task(source, target, pos); };
}

void MainWindow::build_detail(Box& pane) {
    auto& nav = pane.emplace<Box>(Direction::Row, 4);
    nav.semanticId = "taskNavigation";
    nav.align = ui::Align::Center;
    nav.flexShrink = 0;
    project_button_ = &button(nav, "taskProject", "Project", [this] {
        if (current()) set_filter("project:" + current()->project_id);
    });
    project_button_->variant = ui::ButtonVariant::Ghost;
    parent_button_ = &button(nav, "taskParent", "Parent Task", [this] {
        if (current() && !current()->parent_id.empty()) select_task(current()->parent_id);
    });
    parent_button_->variant = ui::ButtonVariant::Ghost;
    nav.emplace<Widget>().flexGrow = 1;
    menu_button(nav, "taskActionsButton", "Task actions…", [this](Menu& m) { task_menu(m); });
    button(nav, "closeDetailsButton", "×", [this] { set_details_visible(false); });
    auto& row = pane.emplace<Box>(Direction::Row, 6);
    row.align = ui::Align::Center;
    row.flexShrink = 0;
    complete_button_ = &row.emplace<ui::ToolButton>("✓", "Complete / Reopen");
    complete_button_->preferred = {34.f, 34.f};
    complete_button_->flexShrink = 0;
    keep(complete_button_->clicked.connect([this] { toggle_current_completion(); }));
    title_ = &row.emplace<ui::LineEdit>();
    title_->semanticId = "taskTitle";
    title_->preferred.height = 36.f;
    title_->minSize.height = 34.f;
    title_->flexGrow = 1;
    keep(title_->changed.connect([this](auto) { schedule_save(); }));
    keep(title_->enterPressed.connect([this] { save_current_task(); }));
    build_properties(pane);
    auto& notes = pane.emplace<Box>(Direction::Row, 6);
    notes.align = ui::Align::Center;
    notes.flexShrink = 0;
    notes.emplace<Label>("Notes", 15).flexGrow = 1;
    feedback_ = &notes.emplace<Label>("", 13, true);
    feedback_->semanticId = "taskSaveFeedback";
    editor_ = &pane.emplace<MarkdownEditor>();
    editor_->minSize.height = 140.f;
    editor_->flexGrow = 1;
    editor_->set_overlays(this);
    keep(editor_->edited.connect([this] { schedule_save(); }));
    editor_->set_image_importer([this](const auto& image) { return import_image(image); });
    editor_->set_link_interceptor([](const std::string&) { return true; });
    keep(editor_->linkActivated.connect([](const std::string& url) {
        if (url.starts_with("https://") || url.starts_with("http://") || url.starts_with("mailto:"))
            nuski::desktop::openExternal(url);
    }));
    build_sections(pane);
}

void MainWindow::build_properties(Box& pane) {
    auto& grid = pane.emplace<ui::GridBox>(std::vector<ui::GridTrack>(3, ui::GridTrack::fr()), 6);
    grid.flexShrink = 0;
    status_ = &grid.emplace<ui::ComboBox>(statuses);
    status_->semanticId = "taskStatus";
    keep(status_->changed.connect([this](size_t index) {
        if (!loading_) change_current_status(static_cast<TaskStatus>(index));
    }));
    due_button_ = &button(grid, "taskDueButton", "Due date…", [this] {
        ctx_.invoke([this](auto& c) {
            open_calendar_picker(*this, c, due_button_->bounds, due_, detail_edit(&MainWindow::due_));
        });
    });
    priority_ = &grid.emplace<ui::ComboBox>(priorities);
    priority_->semanticId = "taskPriority";
    keep(priority_->changed.connect([this](size_t) { schedule_save(); }));
    tags_button_ = &button(grid, "taskTagsButton", "Tags…", [this] { edit_tags(); });
    repeat_button_ = &button(grid, "scheduleRecurrence", "Repeat…", [this] { edit_schedule(true); });
    reminder_button_ = &button(grid, "scheduleReminders", "Reminders…", [this] { edit_schedule(false); });
}
void MainWindow::edit_tags() {
    ctx_.invoke([this](auto& c) {
        auto edit = std::make_unique<ui::LineEdit>(tags_);
        edit->semanticId = "taskTags";
        edit->preferred.width = 300;
        edit->placeholder = "Comma-separated tags";
        edit->keep(edit->changed.connect(detail_edit(&MainWindow::tags_)));
        auto dismiss = guarded([this, field = edit.get()] {
            if (top() == field) ctx_.invoke([this](auto& ctx) { close(ctx); });
        });
        edit->keep(edit->enterPressed.connect(dismiss));
        edit->keep(edit->escapePressed.connect(dismiss));
        push(std::move(edit), c, tags_button_->bounds);
    });
}
void MainWindow::edit_schedule(bool repeat) {
    if (!current()) return;
    if (!repeat && !due_.valid()) return message("Reminders", "Set a due date before adding reminders.");
    ctx_.invoke([this, repeat](auto& c) {
        if (repeat)
            open_recurrence_editor(*this, c, recurrence_, due_, detail_edit(&MainWindow::recurrence_));
        else
            open_reminders_editor(*this, c, reminder_yaml_, detail_edit(&MainWindow::reminder_yaml_));
    });
}

void MainWindow::update_properties() {
    if (!current()) return;
    complete_button_->states.checked = current()->status == TaskStatus::Done;
    apply_tool_button_icon(static_cast<ui::ToolButton&>(*complete_button_),
                           complete_button_->states.checked ? "check" : "circle");
    due_button_->accessibleName = due_.valid() ? "Due: " + due_.format_iso_date() : "Due date…";
    tags_button_->accessibleName = tags_.empty() ? "Tags…" : "Tags: " + tags_;
    tags_button_->tooltip = tags_;
    repeat_button_->accessibleName = recurrence_enabled(recurrence_) ? "Repeats…" : "Repeat…";
    reminder_button_->accessibleName =
        parse_reminder_edit_items(reminder_yaml_).empty() ? "Reminders…" : "Reminders set…";
    repeat_button_->tooltip = recurrence_summary(recurrence_);
    reminder_button_->tooltip = reminders_summary(reminder_yaml_);
}
void MainWindow::build_sections(Box& pane) {
    auto section = [this, &pane](Label*& heading, List*& list, std::string id, std::string action,
                                 std::string label) {
        auto& row = pane.emplace<Box>(Direction::Row, 4);
        row.align = ui::Align::Center;
        row.flexShrink = 0;
        heading = &row.emplace<Label>();
        heading->flexGrow = 1;
        button(row, action, label, [this, action] { trigger_action(action); });
        list = &pane.emplace<List>();
        list->semanticId = id;
        list->flexShrink = 0;
        list->maxSize.height = 96.f;
        list->setMode(List::Mode::Compact);
        list->reorderable = false;
    };
    section(subtasks_heading_, subtasks_, "subtasksList", "task.new_subtask", "Add subtask");
    section(attachments_heading_, attachments_, "attachmentsList", "task.attach", "Add attachment");
    keep(subtasks_->selectionChanged.connect([this](std::string id) { select_task(id); }));
    keep(attachments_->activated.connect([](std::string file, bool) { nuski::desktop::openExternal(file); }));
    keep(attachments_->contextMenuRequested.connect(
        [this](std::string file, float x, float y) { attachment_menu(file, {x, y, 1, 1}); }));
}

void MainWindow::update_sections() {
    const auto& t = *current();
    const auto project = snapshot().projects.find(t.project_id);
    project_button_->accessibleName =
        project == snapshot().projects.end() ? "Project" : project->second.display_name;
    const auto parent = snapshot().tasks.find(t.parent_id);
    parent_button_->visible = parent != snapshot().tasks.end();
    if (parent_button_->visible) parent_button_->accessibleName = parent->second.title;
    std::vector<const TaskRecord*> children;
    for (const auto& [id, child] : snapshot().tasks)
        if (child.parent_id == t.id) children.push_back(&child);
    Choices rows;
    int done = 0;
    for (const auto* child : sort_task_refs(std::move(children), TaskSort::Manual)) {
        if (child->status == TaskStatus::Done) ++done;
        rows.push_back({child->id, child->title, status_label(child->status)});
    }
    subtasks_heading_->accessibleName =
        "Subtasks (" + std::to_string(done) + "/" + std::to_string(rows.size()) + " complete)";
    subtasks_->setItems(std::move(rows));
    const auto assets = Path(t.source_path).parent_path() / "assets";
    Choices files;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(assets, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_symlink(ec) || !it->is_regular_file(ec)) continue;
        files.push_back({it->path().string(), it->path().lexically_relative(assets).generic_string(), {}});
    }
    std::ranges::sort(files, {}, &List::Item::title);
    attachments_heading_->accessibleName = "Attachments (" + std::to_string(files.size()) + ")";
    attachments_->setItems(std::move(files));
    for (auto* list : {subtasks_, attachments_}) {
        list->visible = !list->items().empty();
        list->preferred.height = std::min<size_t>(3, list->items().size()) * 28.f;
    }
}

void MainWindow::attachment_menu(const Path& path, nuski::gfx::RectF anchor) {
    if (!current()) return;
    const auto link =
        markdown_link(path.lexically_relative(Path(current()->source_path).parent_path()).generic_string());
    popup(anchor, [this, path, link](Menu& m) {
        item(m, "Open", [path] { nuski::desktop::openExternal(path.string()); });
        item(m, "Copy Markdown link", [this, link] { ctx_.invoke([&](auto& c) { c.copy(link); }); });
        item(m, "Open containing folder",
             [path] { nuski::desktop::openExternal(path.parent_path().string()); });
    });
}

std::string MainWindow::import_image(const nuski::gfx::Image& image) {
    if (!writable() || !current() || image.pixels.empty()) return {};
    const auto bytes = nuski::gfx::encodePng(image);
    if (bytes.empty()) return {};
    auto result = controller_.attach_bytes(current_task_id_, std::string(bytes.begin(), bytes.end()), ".png");
    if (!result.success) {
        status(result.error);
        return {};
    }
    update_sections();
    return result.relative_link;
}
} // namespace todobench
