// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/main_window.h"
#include "app/icons.h"
#include "app/onboarding_wizard.h"
#include "app/settings_dialog.h"
#include "app/startup_diagnostics.h"
#include "app/theme.h"
#include "domain/timezone.h"
#include "storage/machine_state.h"

#include <nuski/core/unicode_norm.h>
#include <algorithm>
#include <sstream>

namespace todobench {
namespace ui = nuski::ui;
namespace {
std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}
std::vector<std::string> parse_tags(const std::string& text) {
    std::istringstream stream(text);
    std::unordered_set<std::string> seen;
    std::vector<std::string> tags;
    for (std::string tag; std::getline(stream, tag, ',');) {
        tag = nuski::core::toLower(trimmed(tag));
        if (!tag.empty() && seen.insert(tag).second) tags.push_back(tag);
    }
    return tags;
}
std::string join_tags(const std::vector<std::string>& tags) {
    std::string result;
    for (const auto& tag : tags) {
        if (!result.empty()) result += ", ";
        result += tag;
    }
    return result;
}
OpenViewTab all_tasks() {
    return {"All Tasks", {}, TaskSort::Manual, {}, 0, true};
}
Settings load_initial_settings(const std::filesystem::path& path, std::string& error) {
    auto result = load_settings(path / "settings.json");
    if (auto* loaded = std::get_if<Settings>(&result)) {
        if (loaded->formatting_rules.empty()) loaded->formatting_rules = default_formatting_rules();
        return std::move(*loaded);
    }
    error = std::get<SettingsError>(result).message;
    Settings fallback;
    fallback.formatting_rules = default_formatting_rules();
    return fallback;
}
std::string workspace_open_notice(const std::string& settings_error, bool read_only,
                                  const std::string& lock_error, bool has_diagnostics) {
    if (!settings_error.empty()) return settings_error;
    if (read_only) return lock_error;
    return has_diagnostics ? "Workspace opened with diagnostics" : std::string{};
}
template <class T> bool same_members(const std::vector<T>& a, const std::vector<T>& b) {
    return std::unordered_set<T>(a.begin(), a.end()) == std::unordered_set<T>(b.begin(), b.end());
}
bool same_view_tab(const OpenViewTab& open, const OpenViewTab& requested, bool match_presentation) {
    if (open.all_tasks || requested.all_tasks) return open.all_tasks == requested.all_tasks;
    if (open.filter_expression != requested.filter_expression || open.sort != requested.sort) return false;
    if (!match_presentation) return true;
    if (open.layout != requested.layout || !same_members(open.hidden_columns, requested.hidden_columns))
        return false;
    return !requested.expansion_initialized ||
           (open.expansion_initialized && same_members(open.expanded_task_ids, requested.expanded_task_ids));
}
void restore_expansion(TaskTreeView& tree, const OpenViewTab& tab,
                       const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children) {
    if (!tab.expansion_initialized) return;
    const auto& expanded = tab.expanded_task_ids;
    const std::unordered_set<std::string> saved(expanded.begin(), expanded.end());
    for (const auto& [id, group] : children)
        if (tree.is_expanded(id) != saved.contains(id)) tree.set_expanded(id, saved.contains(id));
}
} // namespace

MainWindow::MainWindow(MainWindowOptions options)
    : options_(std::move(options)), monitor_(options_.loop),
      scheduler_([this](const ScheduledReminder& event) { return notify_reminder(event); }) {
    semanticId = "mainWindow";
    role = ui::SemanticRole::Window;
    accessibleName = "TodoBench";
    settings_.open_view_tabs.push_back(all_tasks());
    create_actions();
    create_layout();
    rebuild_tabs();
    refresh_view();
    status("No workspace open");
    setup_desktop();
}

void MainWindow::setup_desktop() {
    if (options_.loop) {
        pool_ = std::make_unique<nuski::ThreadPool>();
        scans_ = std::make_unique<nuski::SerialLane>();
        reminders_ = options_.loop->addTimer(30000, true, guarded([this] { check_reminders(); }));
    }
    if (options_.loop && options_.enable_tray) {
        nuski::desktop::TrayOptions config{
            "TodoBench",
            "todobench",
            launcher_icon_image(),
            {{"show", "Show TodoBench"}, {"reminders", "Reminders"}, {"quit", "Quit"}}};
        tray_icon_ = std::make_unique<nuski::desktop::SystemTrayIcon>(*options_.loop, std::move(config));
        keep(tray_icon_->activated.connect(weak(), &MainWindow::activate));
        keep(tray_icon_->menuActionTriggered.connect(guarded([this](std::string id) {
            if (id == "quit") return quit_application();
            activate();
            if (id == "reminders") show_reminder_inbox();
        })));
    }
    if (options_.dbus) {
        notifications_ = std::make_unique<DesktopNotifications>(*options_.dbus, tray_icon_.get());
        keep(notifications_->clicked.connect(guarded([this] {
            activate();
            show_reminder_inbox();
        })));
    }
}

MainWindow::~MainWindow() {
    detachLifetime();
    stop_services();
}

void MainWindow::stop_services() {
    if (options_.loop) {
        for (auto id : {autosave_, reminders_, inbox_timer_, activation_timer_})
            if (id) options_.loop->cancelTimer(id);
        autosave_ = reminders_ = inbox_timer_ = activation_timer_ = 0;
    }
    monitor_.stop();
    scans_.reset();
    pool_.reset();
    workspace_lock_.release();
}

void MainWindow::attach_context(ui::UiContext& ctx) {
    ctx_ = nuski::WeakRef<ui::UiContext>(ctx);
    apply_theme(settings_, ctx);
    bind_keys();
}

void MainWindow::dispatch_input(const nuski::window::InputEvent& event, ui::UiContext& ctx) {
    // Child widgets can consume presses and Tab traversal before they bubble to the root.
    const auto* pointer = std::get_if<nuski::window::PointerButtonEvent>(&event);
    const auto* key = std::get_if<nuski::window::KeyEvent>(&event);
    const bool pressed = (pointer && pointer->pressed) || (key && key->pressed);
    auto in_details = [&] { return ctx.focused() && ctx.focused()->within(*details_); };
    const bool leaving = pressed && !top() && in_details();
    ctx.dispatch(*this, event);
    if (leaving && !top() && !in_details() && !loading_ && !quitting_) flush_pending_edits();
}

void MainWindow::request_redraw() {
    if (options_.window && !quitting_) options_.window->requestFrame();
}

void MainWindow::activate() {
    if (!options_.window) return;
    options_.window->show();
    options_.window->activate();
    request_redraw();
}

void MainWindow::activate_from_ipc(const Path& workspace) {
    activate();
    log_startup_stage("activation-handled");
    if (workspace.empty() || quitting_) return;
    if (onboarding_ && dynamic_cast<OnboardingWizard*>(top())) ctx_.invoke([this](auto& c) { close(c); });
    if (!options_.loop) return open_workspace(workspace);
    // Acknowledge activation before scanning a potentially slow volume. Never
    // change the workspace underneath a dialog operating on the previous one.
    pending_workspace_ = workspace;
    if (activation_timer_) return;
    activation_timer_ = options_.loop->addTimer(100, true, guarded([this] {
        if (top() || transfer_active_) return;
        options_.loop->cancelTimer(std::exchange(activation_timer_, 0));
        open_workspace(std::exchange(pending_workspace_, Path{}));
        request_redraw();
    }));
}

bool MainWindow::should_hide_to_tray() const {
    return !quitting_ && hide_to_tray_enabled() && tray_icon_ && tray_icon_->isAvailable();
}

bool MainWindow::handle_window_close_request() {
    if (quitting_) return true;
    if (transfer_active_ || !flush_pending_edits()) return false;
    if (should_hide_to_tray()) {
        if (options_.window) options_.window->hide();
        return false;
    }
    quit_application();
    return quitting_;
}

void MainWindow::quit_application() {
    if (quitting_ || transfer_active_ || !flush_pending_edits()) return;
    persist_settings();
    quitting_ = true;
    stop_services();
    if (options_.on_quit)
        options_.on_quit();
    else if (options_.loop)
        options_.loop->quit();
}

std::string MainWindow::startup_state() const {
    if (onboarding_) return "onboarding";
    return workspace_ready_ ? "workspace" : "";
}

void MainWindow::start_session(const Path& requested, bool safe_start) {
    log_startup_stage(safe_start ? "safe-start" : "workspace-restore-started");
    if (safe_start) return show_onboarding();
    const auto root = requested.empty() ? last_workspace() : requested;
    std::string error;
    if (!root.empty() && load_workspace(root, error)) return;
    show_onboarding(false,
                    root.empty() ? "" : "The workspace at " + root.string() + " is unavailable. " + error);
}

void MainWindow::show_onboarding(bool new_only, const std::string& notice) {
    if (onboarding_ || transfer_active_ || !flush_pending_edits()) return;
    ctx_.invoke([&](ui::UiContext& c) {
        auto commit = [self = weak()](const WorkspaceSetup& setup, std::string& error) {
            bool ok = false;
            self.invoke([&](MainWindow& w) {
                ok = w.load_workspace(setup.directory, error, setup.open_existing ? nullptr : &setup.recipe);
            });
            return ok;
        };
        auto& wizard = open_onboarding_wizard(*this, c, commit, new_only, notice, {}, pool_.get());
        onboarding_ = true;
        request_redraw();
        wizard.keep(wizard.finished.connect(guarded([this](bool) { onboarding_ = false; })));
        log_startup_stage("onboarding-visible");
    });
}

void MainWindow::open_workspace(const Path& root) {
    std::string error;
    if (!load_workspace(root, error)) {
        if (!error.empty()) message("Workspace unavailable", error);
        return;
    }
    if (dynamic_cast<OnboardingWizard*>(top())) ctx_.invoke([this](auto& c) { close(c); });
}

bool MainWindow::load_workspace(const Path& root, std::string& error, const WorkspaceRecipe* recipe) {
    error.clear();
    if (quitting_)
        error = "TodoBench is closing. Reopen it to switch workspaces.";
    else if (transfer_active_)
        error = "Wait for the workspace transfer to finish and try again.";
    else if (!flush_pending_edits())
        error = "Resolve the current task's unsaved changes before switching workspaces.";
    if (!error.empty()) return false;
    if (recipe) {
        const auto result = create_sample_workspace(root, *recipe);
        if (result.status != SaveStatus::Saved) {
            error = result.message.empty() ? "Choose an empty, writable folder and try again." : result.message;
            return false;
        }
    }
    persist_settings();
    if (!controller_.open_workspace(root, error)) {
        if (error.empty()) error = "Check that the workspace folder exists and is readable.";
        return false;
    }
    monitor_.stop();
    workspace_lock_.release();
    const Path path(snapshot().root_path);
    std::string lock_error;
    read_only_ = !workspace_lock_.try_acquire(path, lock_error);
    controller_.set_read_only(read_only_);
    remember_workspace(path);
    current_task_id_.clear();
    workspace_ready_ = true;
    std::string settings_error;
    load_preferences(load_initial_settings(path, settings_error));
    if (options_.loop) monitor_.start(path, guarded([this] { handle_external_change(); }));
    const auto notice = workspace_open_notice(settings_error, read_only_, lock_error, !snapshot().diagnostics.empty());
    if (!notice.empty()) status(notice);
    missed_reminders();
    log_startup_stage("workspace-loaded");
    return true;
}

void MainWindow::load_preferences(Settings settings) {
    settings_ = std::move(settings);
    if (options_.on_title_changed) options_.on_title_changed(settings_.workspace_name + " — TodoBench");
    if (options_.on_resize_requested)
        options_.on_resize_requested(settings_.window_width, settings_.window_height);
    const float total = settings_.task_pane_width + settings_.details_pane_width;
    if (total > 0) splitter_->setRatio(settings_.task_pane_width / total);
    ctx_.invoke([this](auto& c) { apply_theme(settings_, c); });
    bind_keys();
    restore_tabs();
}

void MainWindow::open_settings(bool appearance) {
    if (!writable() || !flush_pending_edits()) return;
    std::unordered_map<std::string, std::string> names;
    for (const auto& [id, project] : snapshot().projects) {
        std::string path = project.display_name;
        std::unordered_set<std::string> seen{id};
        auto cur = project.parent_id;
        while (!cur.empty() && seen.insert(cur).second) {
            auto it = snapshot().projects.find(cur);
            if (it == snapshot().projects.end()) break;
            path = it->second.display_name + " / " + path;
            cur = it->second.parent_id;
        }
        names[id] = std::move(path);
    }
    const auto root = snapshot().root_path;
    ctx_.invoke([&](ui::UiContext& c) {
        sync_tab();
        open_settings_dialog(*this, c, settings_, names, tray_icon_ && tray_icon_->isAvailable(), appearance,
                             guarded([this, root](Settings updated) {
                                 if (!writable() || snapshot().root_path != root) return;
                                 settings_.workspace_name = std::move(updated.workspace_name);
                                 settings_.timezone = std::move(updated.timezone);
                                 settings_.theme = std::move(updated.theme);
                                 settings_.theme_overrides = std::move(updated.theme_overrides);
                                 settings_.density = std::move(updated.density);
                                 settings_.keyboard_preset = std::move(updated.keyboard_preset);
                                 settings_.keyboard_overrides = std::move(updated.keyboard_overrides);
                                 settings_.task_pane_width = updated.task_pane_width;
                                 settings_.toolbar_visible = updated.toolbar_visible;
                                 settings_.formatting_rules = std::move(updated.formatting_rules);
                                 settings_.tag_colors = std::move(updated.tag_colors);
                                 settings_.project_icons = std::move(updated.project_icons);
                                 load_preferences(settings_);
                                 persist_settings();
                             }),
                             pool_.get());
    });
}

void MainWindow::persist_settings() {
    if (!writable()) return;
    sync_tab();
    if (bounds.width > 0 && bounds.height > 0) {
        settings_.window_width = static_cast<int>(bounds.width);
        settings_.window_height = static_cast<int>(bounds.height);
    }
    if (settings_.details_visible && pane_->bounds.width > 0) {
        settings_.task_pane_width = static_cast<int>(pane_->bounds.width);
        settings_.details_pane_width = static_cast<int>(details_->bounds.width);
    }
    std::string error;
    if (!save_settings(Path(snapshot().root_path) / "settings.json", settings_, error)) status(error);
}

void MainWindow::status(std::string text) {
    status_bar_->setSegment("message", std::move(text));
    request_redraw();
}
bool MainWindow::writable() const {
    return workspace_ready_ && !read_only_ && !quitting_;
}
const TaskRecord* MainWindow::current() const {
    auto it = snapshot().tasks.find(current_task_id_);
    return it == snapshot().tasks.end() ? nullptr : &it->second;
}

void MainWindow::set_theme(const std::string& theme) {
    if (!flush_pending_edits()) return;
    settings_.theme = theme;
    ctx_.invoke([this](auto& c) { apply_theme(settings_, c); });
    persist_settings();
}
void MainWindow::set_density(const std::string& density) {
    if (!flush_pending_edits()) return;
    settings_.density = density;
    refresh_view();
    persist_settings();
}
void MainWindow::set_keyboard_preset(const std::string& preset) {
    if (!flush_pending_edits()) return;
    settings_.keyboard_preset = preset;
    bind_keys();
    update_layout();
    persist_settings();
}
void MainWindow::set_details_visible(bool show) {
    if (!show && !flush_pending_edits()) return;
    settings_.details_visible = show;
    update_layout();
    persist_settings();
}
void MainWindow::set_sort(TaskSort sort) {
    if (!flush_pending_edits()) return;
    active().sort = sort;
    refresh_view();
    persist_settings();
}
void MainWindow::set_task_layout(const std::string& layout) {
    if (!flush_pending_edits()) return;
    active().layout = layout == "table" ? "table" : "list";
    update_layout();
    persist_settings();
}
void MainWindow::update_layout() {
    const auto& tab = active();
    const bool table = tab.layout == "table";
    tree_->set_layout(tab.layout, tab.hidden_columns);
    tree_->set_drag_enabled(writable() && tab.sort == TaskSort::Manual);
    list_button_->states.checked = !table;
    table_button_->states.checked = table;
    columns_->visible = table;
    toolbar_->visible = settings_.toolbar_visible;
    function_keys_->visible = settings_.keyboard_preset == "total_commander";
    splitter_->setSecondVisible(settings_.details_visible);
    details_button_->states.checked = settings_.details_visible;
    details_button_->accessibleName = settings_.details_visible ? "Hide details" : "Show details";
    pane_->gap = detail_->gap = settings_.density == "compact" ? 3.f : 7.f;
}

OpenViewTab& MainWindow::active() {
    return settings_.open_view_tabs.at(settings_.active_view_tab);
}
void MainWindow::sync_tab() {
    auto& tab = active();
    tab.filter_expression = filter_.expression();
    tab.selected_task_id = current_task_id_;
    tab.scroll_value = static_cast<int>(tree_->scroll_y());
}
void MainWindow::restore_tabs() {
    auto& tabs = settings_.open_view_tabs;
    if (tabs.empty()) {
        for (const auto& p : projects())
            tabs.push_back({p.title, "project:" + p.key, TaskSort::Manual, {}, 0, false});
    }
    auto all = std::find_if(tabs.begin(), tabs.end(), [](const auto& t) { return t.all_tasks; });
    if (all == tabs.end())
        tabs.insert(tabs.begin(), all_tasks());
    else
        std::rotate(tabs.begin(), all, all + 1);
    tabs.front().name = "All Tasks";
    settings_.active_view_tab = std::clamp(settings_.active_view_tab, 0, static_cast<int>(tabs.size() - 1));
    rebuild_tabs();
    load_tab(settings_.active_view_tab);
}
void MainWindow::rebuild_tabs() {
    rebuilding_ = true;
    tabs_->clearTabs();
    for (const auto& t : settings_.open_view_tabs)
        tabs_->addTab(std::to_string(tabs_->tabCount()), t.name, !t.all_tasks);
    tabs_->select(settings_.active_view_tab);
    rebuilding_ = false;
}
void MainWindow::switch_tab(size_t index) {
    if (rebuilding_ || index >= settings_.open_view_tabs.size()) return;
    if (!flush_pending_edits()) {
        rebuilding_ = true;
        tabs_->select(settings_.active_view_tab);
        rebuilding_ = false;
        return;
    }
    sync_tab();
    load_tab(index);
    persist_settings();
}
void MainWindow::load_tab(size_t index) {
    rebuilding_ = true;
    settings_.active_view_tab = static_cast<int>(index);
    tabs_->select(index);
    tree_->clear_selection();
    tree_->set_rows({});
    const auto tab = active();
    filter_.clear();
    filter_.update(tab.filter_expression);
    labels_ = ProjectFilterLabels(snapshot().projects);
    filter_edit_->setText(labels_.display_expression(filter_.expression()));
    filter_error_->visible = false;
    current_task_id_.clear();
    rebuilding_ = false;
    refresh_view();
    load_task(tab.selected_task_id);
    tree_->scroll_to(0, tab.scroll_value);
    update_selection();
}
void MainWindow::close_tab(size_t index) {
    auto& tabs = settings_.open_view_tabs;
    if (index == 0 || index >= tabs.size() || !flush_pending_edits()) return;
    sync_tab();
    tabs.erase(tabs.begin() + index);
    if (index <= static_cast<size_t>(settings_.active_view_tab)) --settings_.active_view_tab;
    rebuild_tabs();
    load_tab(settings_.active_view_tab);
    persist_settings();
}

size_t MainWindow::find_tab(const OpenViewTab& tab, bool match_presentation) const {
    const auto& tabs = settings_.open_view_tabs;
    const auto found = std::ranges::find_if(tabs, [&](const auto& open) {
        return same_view_tab(open, tab, match_presentation);
    });
    return static_cast<size_t>(found - tabs.begin());
}
void MainWindow::open_tab(OpenViewTab tab, bool match_presentation) {
    sync_tab();
    const auto index = find_tab(tab, match_presentation);
    if (index < settings_.open_view_tabs.size()) return switch_tab(index);
    append_tab(std::move(tab));
}
void MainWindow::append_tab(OpenViewTab tab) {
    if (!workspace_ready_ || !flush_pending_edits()) return;
    auto& tabs = settings_.open_view_tabs;
    tab.all_tasks = false;
    tabs.push_back(std::move(tab));
    rebuild_tabs();
    switch_tab(tabs.size() - 1);
}

void MainWindow::set_filter(const std::string& expression) {
    update_filter(expression, true);
}
void MainWindow::clear_filter() {
    set_filter({});
}
void MainWindow::update_filter(std::string expression, bool display) {
    if (rebuilding_) return;
    const bool valid = filter_.update(labels_.canonical_expression(expression));
    filter_error_->accessibleName = filter_.error();
    filter_error_->visible = !valid;
    if (display) {
        rebuilding_ = true;
        filter_edit_->setText(valid ? labels_.display_expression(filter_.expression()) : expression);
        rebuilding_ = false;
    }
    if (!valid) return;
    active().filter_expression = filter_.expression();
    refresh_view();
}
void MainWindow::update_chips() {
    if (!ctx_.alive()) {
        while (!chips_->children().empty()) chips_->take(*chips_->children().back());
    } else {
        for (const auto& child : chips_->children()) {
            if (!child->visible) continue;
            child->visible = false;
            child->semanticId.clear();
            ctx_.invoke([&](auto& c) { c.destroyLater(*child); });
        }
    }
    size_t index = 0;
    for (const auto& token : filter_.tokens()) {
        button(*chips_, "filterChip" + std::to_string(index), labels_.display_expression(token) + " ×",
               [this, index] {
                   filter_.remove_token(index);
                   set_filter(filter_.expression());
               });
        ++index;
    }
    chips_->visible = index > 0;
}

void MainWindow::refresh_view() {
    rebuilding_ = true;
    const auto& data = snapshot();
    const auto spec = expand_project_filter(filter_.active_filter(), data.projects);
    today_ = ZonedDateTime::from_instant(now_utc(), zone()).date;
    std::vector<const TaskRecord*> visible, roots;
    std::unordered_set<std::string> ids;
    for (const auto& [id, t] : data.tasks) {
        if (!matches_filter(t, spec, data.projects, today_)) continue;
        visible.push_back(&t);
        ids.insert(id);
    }
    std::unordered_map<std::string, std::vector<const TaskRecord*>> children;
    for (auto* t : sort_task_refs(std::move(visible), active().sort)) {
        if (ids.contains(t->parent_id))
            children[t->parent_id].push_back(t);
        else
            roots.push_back(t);
    }
    const auto& scope = filter_.active_filter().project_ids;
    tree_->set_tree(roots, children, settings_, data, scope.size() == 1 ? scope.front() : "");
    restore_expansion(*tree_, active(), children);
    if (tree_->current_task_id() != current_task_id_) tree_->set_current_task_id(current_task_id_);
    labels_ = ProjectFilterLabels(data.projects);
    if (!filter_error_->visible && !filter_edit_->states.focused)
        filter_edit_->setText(labels_.display_expression(filter_.expression()));
    update_chips();
    update_layout();
    rebuilding_ = false;
    empty_->visible = ids.empty();
    empty_->accessibleName = data.tasks.empty() ? "No tasks yet. Add a task to get started."
                                                : "No tasks match this view. Adjust or clear the filter.";
    if (!workspace_ready_) empty_->accessibleName = "Open or create a workspace to begin.";
    status(std::to_string(ids.size()) + " of " + std::to_string(data.tasks.size()) + " tasks");
    status_bar_->setSegment("access", read_only_ ? "Read-only" : "", true);
    rebuild_schedule();
    update_selection();
}
void MainWindow::update_selection() {
    if (!workspace_ready_)
        empty_detail_->accessibleName = "Open or create a workspace to begin.";
    else if (snapshot().tasks.empty())
        empty_detail_->accessibleName = "Create your first task.";
    else
        empty_detail_->accessibleName = "Select a task to view its details.";
    const auto n = tree_->selected_task_ids().size();
    count_->accessibleName = std::to_string(n) + " selected";
    selection_->visible = n > 1;
    outside_->visible = current() && !std::ranges::any_of(tree_->visible_rows(), [this](const auto& row) {
        return row.task_id == current_task_id_;
    });
    update_actions();
}
void MainWindow::show_current() {
    const auto id = current_task_id_;
    switch_tab(0);
    clear_filter();
    tree_->expand_all();
    select_task(id);
}

void MainWindow::select_task(const std::string& task_id) {
    const auto id = task_id;
    if (id == current_task_id_) {
        if (tree_->current_task_id() != id) tree_->set_current_task_id(id);
        return;
    }
    if (!flush_pending_edits()) {
        rebuilding_ = true;
        tree_->set_current_task_id(current_task_id_);
        rebuilding_ = false;
        return;
    }
    load_task(id);
    update_selection();
}
void MainWindow::load_task(std::string id) {
    const bool same = id == current_task_id_;
    current_task_id_ = snapshot().tasks.contains(id) ? id : "";
    loading_ = true;
    dirty_ = paused_ = false;
    rebuilding_ = true;
    if (!same && tree_->current_task_id() != current_task_id_) tree_->clear_selection();
    tree_->set_current_task_id(current_task_id_);
    rebuilding_ = false;
    const auto* task = current();
    details_->active = task ? 1 : 0;
    if (task) {
        if (!same || title_->text() != task->title) title_->setText(task->title);
        status_->select(static_cast<size_t>(task->status));
        priority_->select(static_cast<size_t>(task->priority));
        due_ = parse_iso_date(task->due_yaml);
        tags_ = join_tags(task->tags);
        recurrence_ = task->recurrence_yaml;
        reminder_yaml_ = task->reminders_yaml;
        editor_->set_task_directory(Path(task->source_path).parent_path());
        if (!same || editor_->markdown() != task->body) editor_->set_markdown(task->body);
        editor_->mark_clean();
        editor_->set_history(controller_.task_history(id));
        feedback_->accessibleName = read_only_ ? "Read-only" : "";
        update_properties();
        update_sections();
    }
    loading_ = false;
}
TaskRecord MainWindow::draft() const {
    auto t = *current();
    t.title = trimmed(title_->text());
    t.body = editor_->markdown();
    if (tags_ != join_tags(t.tags)) t.tags = parse_tags(tags_);
    t.priority = static_cast<Priority>(priority_->currentIndex());
    if (parse_iso_date(t.due_yaml) != due_) t.due_yaml = due_.valid() ? due_.format_iso_date() : "null";
    t.recurrence_yaml = recurrence_;
    t.reminders_yaml = reminder_yaml_;
    return t;
}
void MainWindow::schedule_save() {
    if (loading_ || !writable() || !current()) return;
    dirty_ = true;
    actions_.setEnabled("workspace.undo", true);
    if (paused_) return;
    feedback_->accessibleName = "Unsaved";
    if (auto* loop = options_.loop) {
        if (autosave_) loop->cancelTimer(autosave_);
        autosave_ = loop->addTimer(500, false, guarded([this] {
                                       autosave_ = 0;
                                       commit_edits();
                                       request_redraw();
                                   }));
    }
}
bool MainWindow::commit_edits() {
    if (autosave_) options_.loop->cancelTimer(std::exchange(autosave_, 0));
    if (conflict_) return false;
    if (!current() || (!dirty_ && !editor_->is_dirty())) return true;
    if (!writable()) return false;
    auto task = draft();
    if (task.title.empty()) {
        feedback_->accessibleName = "Task title cannot be empty";
        return false;
    }
    const auto result = controller_.save_task(std::move(task), true);
    if (result.status == SaveStatus::Conflict) {
        show_conflict();
        return false;
    }
    if (result.status != SaveStatus::Saved) {
        feedback_->accessibleName = result.message;
        return false;
    }
    loading_ = true;
    editor_->mark_clean();
    editor_->set_task_directory(Path(current()->source_path).parent_path());
    if (editor_->markdown() != current()->body) editor_->set_markdown(current()->body);
    editor_->set_history(controller_.task_history(current_task_id_));
    update_sections();
    loading_ = dirty_ = paused_ = false;
    feedback_->accessibleName = "Saved";
    if (options_.loop) monitor_.request_scan();
    refresh_view();
    return true;
}
bool MainWindow::flush_pending_edits() {
    if (!commit_edits()) return false;
    controller_.finish_edit_session();
    return true;
}
void MainWindow::save_current_task() {
    if (writable() && current()) dirty_ = true;
    flush_pending_edits();
}

void MainWindow::handle_external_change() {
    if (!workspace_ready_ || conflict_ || quitting_) return;
    if (scanning_) {
        pending_scan_ = true;
        return;
    }
    const Path root(snapshot().root_path);
    auto result = load_settings(root / "settings.json");
    auto* fresh = std::get_if<Settings>(&result);
    if (fresh && fresh->source_hash != settings_.source_hash && !dirty_ && !editor_->is_dirty()) {
        sync_tab();
        if (read_only_ || !settings_changed(settings_))
            load_preferences(std::move(*fresh));
        else
            persist_settings();
    }
    scanning_ = true;
    const auto generation = controller_.generation();
    auto scan = [root] {
        try {
            return std::make_pair(WorkspaceScanner{}.scan(root), std::string{});
        } catch (const std::exception& e) {
            return std::make_pair(WorkspaceSnapshot{}, std::string(e.what()));
        }
    };
    auto done = [generation](MainWindow& w, auto result) {
        w.scan_finished(std::move(result.first), generation, result.second);
    };
    if (scans_)
        (void)scans_->submitTo(*options_.loop, weak(), scan, done);
    else
        done(*this, scan());
}
void MainWindow::scan_finished(WorkspaceSnapshot data, size_t generation, std::string error) {
    scanning_ = false;
    if (quitting_) return;
    if (!error.empty())
        status("Refresh failed: " + error);
    else if (generation != controller_.generation())
        pending_scan_ = true;
    else if (!conflict_)
        accept_scan(std::move(data), generation);
    if (std::exchange(pending_scan_, false)) handle_external_change();
    request_redraw();
}
void MainWindow::accept_scan(WorkspaceSnapshot data, size_t generation) {
    const bool unsaved = current() && (dirty_ || editor_->is_dirty());
    if (unsaved) {
        auto it = data.tasks.find(current_task_id_);
        if (it == data.tasks.end() || current()->source_hash != it->second.source_hash) return show_conflict();
    }
    if (!controller_.accept_snapshot(std::move(data), generation)) return;
    if (!unsaved) load_task(current_task_id_);
    refresh_view();
}
} // namespace todobench
