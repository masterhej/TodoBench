// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/desktop_notifications.h"
#include "app/markdown_editor.h"
#include "app/task_presentation.h"
#include "app/workspace_controller.h"
#include "domain/filter_session.h"
#include "domain/project_filter_labels.h"
#include "domain/reminder_scheduler.h"
#include "storage/workspace_lock.h"
#include "storage/workspace_monitor.h"

#include <nuski/ui/app_chrome.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/virtual_list.h>
#include <nuski/window/window.h>

namespace todobench {

struct WorkspaceRecipe;

struct MainWindowOptions {
    nuski::EventLoop* loop{nullptr};
    nuski::window::Window* window{nullptr};
    nuski::desktop::DbusSession* dbus{nullptr};
    bool enable_tray{true};
    std::function<void()> on_quit;
    std::function<void(std::string_view)> on_title_changed;
    std::function<void(int, int)> on_resize_requested;
};

class MainWindow final : public nuski::ui::OverlayStack {
  public:
    explicit MainWindow(MainWindowOptions options = {});
    ~MainWindow() override;
    void attach_context(nuski::ui::UiContext& ctx);
    void open_workspace(const std::filesystem::path& root);
    void start_session(const std::filesystem::path& requested = {}, bool safe_start = false);
    std::string startup_state() const;
    bool handle_window_close_request();
    void quit_application();
    bool should_hide_to_tray() const;
    void activate_from_ipc(const std::filesystem::path& workspace = {});
    const WorkspaceController& controller() const noexcept { return controller_; }
    const Settings& settings() const noexcept { return settings_; }
    const std::string& current_task_id() const noexcept { return current_task_id_; }
    bool is_read_only() const noexcept { return read_only_; }
    TaskTreeView* task_view() const noexcept { return tree_; }
    MarkdownEditor* markdown_editor() const noexcept { return editor_; }
    nuski::ui::ActionRegistry& actions() noexcept { return actions_; }
    bool trigger_action(std::string_view id);
    void select_task(const std::string& task_id);
    void set_filter(const std::string& expression);
    void clear_filter();
    void set_task_layout(const std::string& layout);
    void set_details_visible(bool visible);
    void set_sort(TaskSort sort);
    void set_theme(const std::string& theme);
    void set_density(const std::string& density);
    void set_keyboard_preset(const std::string& preset);
    bool flush_pending_edits();
    void handle_external_change();
    void check_reminders();
    void show_onboarding(bool new_only = false, const std::string& notice = {});
    void open_settings(bool appearance = false);
    void show_reminder_inbox();
    void show_diagnostics();
    void export_as_mdbase();
    void import_from_mdbase();
    void create_task_with_title(const std::string& title);
    void create_subtask_with_title(const std::string& title);
    void toggle_current_completion();
    void change_current_status(TaskStatus status);
    void duplicate_current_task();
    void trash_current_task();
    void undo_workspace(bool redo = false);
    void save_current_task();
    void dispatch_input(const nuski::window::InputEvent&, nuski::ui::UiContext&);
    bool onKey(const nuski::ui::KeyEvent&, nuski::ui::UiContext&) override;

  private:
    class MainMenuBar;
    using Path = std::filesystem::path;
    using Callback = std::function<void()>;
    using Menu = nuski::ui::PopupMenu;
    using Dialog = nuski::ui::ModalDialog;
    using Box = nuski::ui::FlexBox;
    using Button = nuski::ui::Button;
    using Label = nuski::ui::Label;
    using List = nuski::ui::VirtualList;
    using Choices = std::vector<List::Item>;
    using Ids = std::vector<std::string>;
    using Input = std::function<void(std::string)>;
    using Populate = std::function<void(Menu&)>;
    nuski::WeakRef<MainWindow> weak() { return nuski::WeakRef<MainWindow>(*this); }
    template <class F> auto guarded(F fn) {
        return [self = weak(), fn = std::move(fn)](auto... args) {
            self.invoke([&](MainWindow&) { fn(std::move(args)...); });
        };
    }
    template <class T> auto detail_edit(T MainWindow::*field) {
        return guarded([this, field, task_id = current_task_id_, root = snapshot().root_path](T value) {
            if (!writable() || task_id != current_task_id_ || root != snapshot().root_path || !current())
                return;
            this->*field = std::move(value);
            update_properties();
            schedule_save();
        });
    }

    const WorkspaceSnapshot& snapshot() const { return controller_.snapshot(); }
    const TaskRecord* current() const;
    bool writable() const;
    void setup_desktop();
    void stop_services();
    void activate();
    void request_redraw();
    bool load_workspace(const Path&, std::string&, const WorkspaceRecipe* recipe = nullptr);
    void load_preferences(Settings);
    void persist_settings();
    void status(std::string);
    void create_actions();
    void add_action(std::string, std::string, Callback, std::string shortcut = {});
    void bind_keys();
    void update_actions();
    void create_layout();
    void build_tasks(Box&);
    void wire_tree();
    void build_detail(Box&);
    void build_properties(Box&);
    void build_sections(Box&);
    void edit_tags();
    void edit_schedule(bool);
    void update_properties();
    void update_sections();
    void attachment_menu(const Path&, nuski::gfx::RectF);
    std::string import_image(const nuski::gfx::Image&);
    void import_attachment();
    Button& button(Widget&, std::string, std::string, Callback);
    Button& menu_button(Widget&, std::string, std::string, Populate);
    void popup(nuski::gfx::RectF, Populate, bool keyboard = false, Button* heading = nullptr);
    void item(Menu&, std::string, Callback, std::optional<bool> checked = {});
    void menu_actions(Menu&, std::initializer_list<const char*>);
    void main_menu(Menu&, const std::string&);
    void view_menu(Menu&);
    void tab_menu(Menu&);
    void tab_item(Menu&, OpenViewTab, bool match_presentation = false);
    void daily_views(Menu&);
    void sort_menu(Menu&);
    void columns_menu(Menu&);
    void bulk_menu(Menu&);
    void task_menu(Menu&);
    void appearance_menu(Menu&);
    void refresh_view();
    void update_selection();
    void update_chips();
    void update_layout();
    void update_filter(std::string, bool);
    void load_task(std::string);
    void schedule_save();
    bool commit_edits();
    TaskRecord draft() const;
    void show_conflict();
    void accept_scan(WorkspaceSnapshot, size_t);
    void scan_finished(WorkspaceSnapshot, size_t, std::string);
    bool drop_task(std::string, std::string, DropPosition);
    void record_expansion(const std::string&, bool);
    OpenViewTab& active();
    void sync_tab();
    void restore_tabs();
    void rebuild_tabs();
    void switch_tab(size_t);
    void load_tab(size_t);
    void close_tab(size_t);
    size_t find_tab(const OpenViewTab&, bool match_presentation) const;
    void open_tab(OpenViewTab, bool match_presentation = false);
    void append_tab(OpenViewTab);
    static OpenViewTab from_saved(const SavedView&);
    void new_tab();
    void saved_view(std::string);
    void save_view(std::string);
    void show_current();
    void present(std::unique_ptr<Dialog>);
    void message(std::string, std::string);
    void confirm(std::string, std::string, Callback);
    void prompt(std::string, std::string, Input);
    void choose(std::string, Choices, Input);
    void completed(bool, const std::string&, std::string id = {});
    void complete(bool);
    void bulk(std::string, int);
    void restore_task();
    std::string creation_project() const;
    Choices projects(bool archived = false) const;
    void project_action(std::string);
    void change_project(std::string, std::string);
    void choose_workspace();
    void archive(bool);
    void run_archive(bool, Path, Path);
    void transfer(std::unique_ptr<Dialog>);
    void rebuild_schedule();
    void persist_reminders();
    void missed_reminders();
    bool notify_reminder(const ScheduledReminder&);
    std::vector<ScheduledReminder> pending_reminders() const;
    void update_inbox(List&);
    void reminder_action(const ScheduledReminder&, std::string);
    std::string zone() const;

    MainWindowOptions options_;
    nuski::WeakRef<nuski::ui::UiContext> ctx_;
    nuski::ui::ActionRegistry actions_;
    WorkspaceController controller_;
    Settings settings_;
    WorkspaceMonitor monitor_;
    WorkspaceLock workspace_lock_;
    std::unique_ptr<nuski::ThreadPool> pool_;
    std::unique_ptr<nuski::SerialLane> scans_;
    std::unique_ptr<nuski::desktop::SystemTrayIcon> tray_icon_;
    std::unique_ptr<DesktopNotifications> notifications_;
    ReminderScheduler scheduler_;
    nuski::EventLoop::TimerId autosave_{}, reminders_{}, inbox_timer_{}, activation_timer_{};
    Path pending_workspace_;
    bool read_only_{}, quitting_{}, workspace_ready_{}, onboarding_{}, transfer_active_{};
    bool scanning_{}, pending_scan_{}, conflict_{}, paused_{}, dirty_{}, loading_{}, rebuilding_{};
    std::string current_task_id_, tags_, recurrence_, reminder_yaml_;
    CivilDate due_, today_;
    FilterSession filter_;
    ProjectFilterLabels labels_;
    MainMenuBar* menu_bar_{};
    nuski::ui::ToolBar* toolbar_{};
    nuski::ui::StatusBar* status_bar_{};
    nuski::ui::Splitter* splitter_{};
    nuski::ui::TabBar* tabs_{};
    nuski::ui::LineEdit *filter_edit_{}, *title_{};
    nuski::ui::ComboBox *priority_{}, *status_{};
    nuski::ui::StackBox* details_{};
    Box *chips_{}, *selection_{}, *function_keys_{}, *pane_{}, *detail_{};
    Label *count_{}, *filter_error_{}, *outside_{}, *empty_{}, *empty_detail_{}, *feedback_{},
        *subtasks_heading_{}, *attachments_heading_{};
    Button *columns_{}, *details_button_{}, *list_button_{}, *table_button_{}, *project_button_{},
        *parent_button_{}, *due_button_{}, *tags_button_{}, *repeat_button_{}, *reminder_button_{},
        *complete_button_{};
    TaskTreeView* tree_{};
    MarkdownEditor* editor_{};
    List *subtasks_{}, *attachments_{};
};
} // namespace todobench
