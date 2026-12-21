// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"

#include "app/calendar_picker.h"
#include "app/main_window.h"
#include "app/markdown_history_view.h"
#include "app/markdown_visual_view.h"
#include "app/mdbase_transfer_wizard.h"
#include "app/onboarding_wizard.h"
#include "app/settings_dialog.h"
#include "app/task_schedule_editor.h"
#include "app/theme.h"
#include "domain/timezone.h"
#include "storage/front_matter_codec.h"
#include "storage/machine_state.h"
#include "storage/sample_workspaces.h"

#include <nuski/agent/test_harness.h>
#include <nuski/core/crypto.h>
#include <nuski/gfx/font.h>
#include <nuski/gfx/image.h>
#include <nuski/gfx/software_backend.h>
#include <nuski/ui/text_controls.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace todobench;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace gfx = nuski::gfx;
namespace ui = nuski::ui;
namespace win = nuski::window;

const gfx::FontFace& sans_font() {
    static const auto font = [] {
        if (auto system = gfx::defaultSystemFont()) {
            if (auto face = gfx::FontFace::loadFile(system->path, system->face_index)) return *face;
        }
        for (const auto& f : gfx::discoverSystemFonts()) {
            if (auto face = gfx::FontFace::loadFile(f.path, f.face_index)) return *face;
        }
        TB_FAIL("No usable system font");
    }();
    return font;
}

const gfx::FontFace& mono_font() {
    static const auto font = []() -> gfx::FontFace {
#ifdef _WIN32
        const char* windir = std::getenv("WINDIR");
        const fs::path root = fs::path(windir && *windir ? windir : "C:\\Windows") / "Fonts";
        const std::array candidates{root / "consola.ttf", root / "cour.ttf"};
#elif defined(__APPLE__)
        const std::array candidates{fs::path("/System/Library/Fonts/Menlo.ttc"),
                                    fs::path("/System/Library/Fonts/SFNSMono.ttf"),
                                    fs::path("/System/Library/Fonts/Monaco.ttf")};
#else
        const std::array candidates{fs::path("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"),
                                    fs::path("/usr/share/fonts/TTF/DejaVuSansMono.ttf"),
                                    fs::path("/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf"),
                                    fs::path("/usr/share/fonts/noto/NotoSansMono-Regular.ttf")};
#endif
        for (const auto& path : candidates) {
            if (auto face = gfx::FontFace::loadFile(path, 0)) return *face;
        }
        for (const auto& f : gfx::discoverSystemFonts()) {
            const auto& name = f.names.family;
            if (name.find("Mono") == name.npos && name.find("Courier") == name.npos &&
                name.find("Consolas") == name.npos && name.find("Menlo") == name.npos)
                continue;
            if (auto face = gfx::FontFace::loadFile(f.path, f.face_index)) return *face;
        }
        return sans_font();
    }();
    return font;
}

const std::vector<gfx::FontFace>& fast_fallback_faces() {
    static const auto faces = [] {
        std::vector<gfx::FontFace> loaded;
#ifdef _WIN32
        const char* windir = std::getenv("WINDIR");
        const fs::path root = fs::path(windir && *windir ? windir : "C:\\Windows") / "Fonts";
        const std::array candidates{root / "seguisym.ttf", root / "arial.ttf"};
#elif defined(__APPLE__)
        const std::array candidates{fs::path("/System/Library/Fonts/LucidaGrande.ttc"),
                                    fs::path("/System/Library/Fonts/Apple Symbols.ttf"),
                                    fs::path("/System/Library/Fonts/SFNS.ttf"),
                                    fs::path("/System/Library/Fonts/Supplemental/Arial Unicode.ttf")};
#else
        const std::array candidates{fs::path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
                                    fs::path("/usr/share/fonts/TTF/DejaVuSans.ttf"),
                                    fs::path("/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf"),
                                    fs::path("/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf")};
#endif
        for (const auto& path : candidates) {
            if (auto face = gfx::FontFace::loadFile(path, 0)) loaded.push_back(std::move(*face));
        }
        return loaded;
    }();
    return faces;
}

void configure_fonts(ui::UiContext& context) {
    for (const auto& face : fast_fallback_faces()) context.glyphs.fonts.addFallback(face);
    context.glyphs.fonts.enableSystemFallbacks();
    context.setMonospaceFont(mono_font());
}

template <typename T> T& control(ui::Widget& root, std::string_view id) {
    auto* result = dynamic_cast<T*>(root.find(id));
    TB_VERIFY2(result, id);
    return *result;
}

template <typename T> T& direct_child(ui::Widget& parent) {
    for (const auto& child : parent.children()) {
        if (auto* match = dynamic_cast<T*>(child.get())) return *match;
    }
    TB_FAIL("Missing dialog control");
}

void require_saved(const SaveResult& result) {
    TB_VERIFY2(result.status == SaveStatus::Saved, result.message);
}

Settings read_settings(const fs::path& root) {
    auto result = load_settings(root / "settings.json");
    if (const auto* error = std::get_if<SettingsError>(&result)) TB_FAIL(error->message);
    return std::get<Settings>(std::move(result));
}

struct MainWindowHarness {
    tb::test::TempDir temp;
    const fs::path root = temp.path() / "workspace";
    bool quit = false;
    nuski::agent::AgentHarness harness;
    MainWindow& window;
    TaskTreeView& tree;

    // The harness must own the event loop before MainWindow starts its services.
    MainWindow& mount() {
        set_machine_state_directory(temp.path() / "state");
        configure_fonts(harness.context());
        MainWindowOptions options;
        options.loop = &harness.loop();
        options.enable_tray = false;
        options.on_quit = [this] { quit = true; };
        auto& main_window = harness.root().emplace<MainWindow>(std::move(options));
        main_window.attach_context(harness.context());
        return main_window;
    }

    explicit MainWindowHarness(unsigned width = 1280, unsigned height = 820)
        : harness(std::make_unique<ui::StackBox>(), sans_font(), width, height), window(mount()),
          tree(*window.task_view()) {
        settle();
    }

    ~MainWindowHarness() { set_machine_state_directory({}); }

    void settle() {
        TB_VERIFY(harness.settle());
        TB_VERIFY(harness.bridge().hasCoherentPixels());
    }

    void open() {
        window.open_workspace(root);
        settle();
        TB_COMPARE(window.startup_state(), "workspace");
        TB_COMPARE(fs::path(snapshot().root_path), fs::canonical(root));
        TB_VERIFY(!window.top());
    }

    void create() {
        require_saved(WorkspaceStore::create_workspace(root, "QA"));
        open();
        TB_VERIFY(!window.is_read_only());
    }

    const WorkspaceSnapshot& snapshot() const { return window.controller().snapshot(); }
    const TaskRecord& current() const { return snapshot().tasks.at(window.current_task_id()); }
    const OpenViewTab& active() const {
        const auto& settings = window.settings();
        return settings.open_view_tabs.at(settings.active_view_tab);
    }

    std::string add(const std::string& title) {
        window.create_task_with_title(title);
        TB_COMPARE(current().title, title);
        return current().id;
    }

    template <class T> T& get(std::string_view id) { return control<T>(window, id); }

    template <class T = ui::ModalDialog> T& overlay() {
        auto* top = dynamic_cast<T*>(window.top());
        TB_VERIFY(top);
        return *top;
    }

    void activate(std::string_view id) {
        auto& button = control<ui::Button>(window.top() ? *window.top() : window, id);
        TB_VERIFY2(button.states.enabled, id);
        button.activate(harness.context());
    }

    void press(win::Key key, std::uint8_t mods = win::ModNone) {
        window.dispatch_input(win::KeyEvent{key, 0, true, false, mods, {}}, harness.context());
    }

    void choose(std::string_view menu, std::string_view name) {
        activate(menu);
        auto& popup = overlay<ui::PopupMenu>();
        for (const auto& item : popup.children()) {
            if (item->accessibleName != name) continue;
            TB_VERIFY2(item->states.enabled, name);
            dynamic_cast<ui::Button&>(*item).activate(harness.context());
            TB_VERIFY(!window.top());
            return;
        }
        TB_FAIL(name);
    }

    void tab(std::string_view name) { choose("openTabButton", name); }

    void source(const std::string& text) {
        window.markdown_editor()->set_active_tab(1);
        get<ui::TextEdit>("markdownSource").setText(text);
        TB_COMPARE(window.markdown_editor()->markdown(), text);
    }

    void due(CivilDate date) {
        activate("taskDueButton");
        auto& picker = overlay<CalendarPicker>();
        picker.set_selected_date(date);
        TB_VERIFY(picker.onKey({win::Key::Return, 0, true, false, win::ModNone, {}}, harness.context()));
        TB_VERIFY(!window.top());
    }

    void scan_until(auto ready, bool settle_after = true) {
        window.handle_external_change();
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready() && std::chrono::steady_clock::now() < deadline) {
            if (!harness.loop().runOnce()) std::this_thread::sleep_for(1ms);
        }
        TB_VERIFY2(ready(), "Timed out waiting for the external workspace scan");
        if (settle_after) settle();
    }

    void erase_externally(const std::string& id, bool settle_after = true) {
        TB_VERIFY(fs::remove(snapshot().tasks.at(id).source_path));
        scan_until([&] { return !snapshot().tasks.contains(id); }, settle_after);
    }

    gfx::RectF row(std::string_view id) const {
        const auto& rows = tree.visible_rows();
        const auto it = std::ranges::find(rows, id, &TaskRowModel::task_id);
        TB_VERIFY2(it != rows.end(), id);
        return tree.row_bounds(it - rows.begin());
    }

    void drag_onto(const std::string& source_id, const std::string& target_id) {
        settle();
        const auto from = row(source_id);
        const auto to = row(target_id);
        const float x = from.x + 150.f;
        const float y = to.y + to.height * 0.5f;
        auto& context = harness.context();
        window.dispatch_input(
            win::PointerButtonEvent{x, from.y + from.height * 0.5f, win::MouseButton::Left, true}, context);
        window.dispatch_input(win::PointerMoveEvent{x, y}, context);
        window.dispatch_input(win::PointerButtonEvent{x, y, win::MouseButton::Left, false}, context);
        settle();
    }
};

TB_TEST(empty_shell_and_missing_workspace_recovery) {
    MainWindowHarness h;
    TB_VERIFY(h.tree.visible_rows().empty());
    TB_VERIFY(h.get<ui::LineEdit>("taskFilter").within(h.get<ui::FlexBox>("taskPane")));
    TB_COMPARE(h.get<ui::StackBox>("detailStack").active, 0u);
    TB_VERIFY(!h.window.trigger_action("task.create"));
    remember_workspace(h.root);
    h.window.start_session();
    h.settle();
    TB_COMPARE(h.window.startup_state(), "onboarding");
    const auto& notice = control<ui::Label>(h.overlay<OnboardingWizard>(), "startupNotice");
    TB_VERIFY(notice.accessibleName.find("unavailable") != std::string::npos);
    TB_VERIFY(!fs::exists(h.root));
    h.overlay().reject();
    TB_COMPARE(last_workspace(), h.root);
}

TB_TEST(menu_shortcuts_and_arrow_navigation_restore_keyboard_focus) {
    MainWindowHarness h;
    auto& context = h.harness.context();
    auto& file = h.get<ui::Button>("menuFile");
    context.focus(&file);
    h.press(win::Key::Return);
    auto& menu = h.overlay<ui::PopupMenu>();
    TB_VERIFY(control<ui::Button>(menu, "popup/workspace.new").states.selected);
    auto& open = control<ui::Button>(menu, "popup/workspace.open");
    TB_COMPARE(open.semanticDescription(), "Ctrl+O");
    TB_VERIFY(open.tooltip.empty());

    h.press(win::Key::Right);
    auto& edit = h.overlay<ui::PopupMenu>();
    TB_COMPARE(control<ui::Button>(edit, "popup/edit.find").semanticDescription(), "Ctrl+F");
    TB_VERIFY(std::ranges::any_of(edit.children(), [](const auto& item) { return item->states.selected; }));
    h.press(win::Key::Left);
    TB_VERIFY(control<ui::Button>(h.overlay<ui::PopupMenu>(), "popup/workspace.new").states.selected);
    h.press(win::Key::Left);
    TB_VERIFY(control<ui::Button>(h.overlay<ui::PopupMenu>(), "popup/help.start").states.selected);
    h.press(win::Key::Escape);
    TB_VERIFY(!h.window.top());
    TB_VERIFY(context.focused() == &file);
    TB_VERIFY(!h.get<ui::Button>("menuHelp").states.expanded);
}

TB_TEST(menu_hover_switches_without_highlighting_and_preserves_workspace_focus) {
    MainWindowHarness h;
    auto& context = h.harness.context();
    context.focus(&h.tree);
    const auto file = h.get<ui::Button>("menuFile").bounds;
    for (bool down : {true, false})
        h.window.dispatch_input(win::PointerButtonEvent{file.x + 5, file.y + 5, win::MouseButton::Left, down},
                                context);
    auto selected = [](const auto& item) { return item->states.selected; };
    TB_VERIFY(std::ranges::none_of(h.overlay<ui::PopupMenu>().children(), selected));
    const auto task = h.get<ui::Button>("menuTask").bounds;
    h.window.dispatch_input(win::PointerMoveEvent{task.x + 5, task.y + 5}, context);
    auto& menu = h.overlay<ui::PopupMenu>();
    TB_VERIFY(menu.find("popup/task.save"));
    TB_VERIFY(std::ranges::none_of(menu.children(), selected));
    h.press(win::Key::Escape);
    TB_VERIFY(!h.window.top());
    TB_VERIFY(context.focused() == &h.tree);
}

TB_TEST(shift_f10_highlights_the_first_task_action) {
    MainWindowHarness h;
    h.create();
    h.add("Context menu");
    h.settle();
    h.harness.context().focus(&h.tree);
    h.press(win::Key::F10, win::ModShift);
    TB_VERIFY(control<ui::Button>(h.overlay<ui::PopupMenu>(), "popup/task.create").states.selected);
    h.press(win::Key::Escape);
    TB_VERIFY(h.harness.context().focused() == &h.tree);
}

TB_TEST(onboarding_return_press_and_release_advance_only_one_page) {
    MainWindowHarness h;
    h.window.show_onboarding();
    h.settle();
    auto& context = h.harness.context();
    context.focus(nullptr);
    TB_COMPARE(h.overlay<OnboardingWizard>().current_page(), 0);
    h.press(win::Key::Return);
    TB_COMPARE(h.overlay<OnboardingWizard>().current_page(), 1);
    const win::KeyEvent release{win::Key::Return, 0, false, false, win::ModNone, {}};
    h.window.dispatch_input(release, context);
    TB_COMPARE(h.overlay<OnboardingWizard>().current_page(), 1);
    // UiContext may filter releases before they reach the dialog.
    TB_VERIFY(!h.overlay<OnboardingWizard>().onKey(release, context));
    TB_COMPARE(h.overlay<OnboardingWizard>().current_page(), 1);
}

TB_TEST(onboarding_creates_workspace_and_restores_startup) {
    MainWindowHarness h;
    h.window.start_session({}, true);
    h.settle();
    TB_COMPARE(h.window.startup_state(), "onboarding");
    auto& wizard = h.overlay<OnboardingWizard>();
    TB_VERIFY(wizard.go_next());
    wizard.select_workflow(0);
    TB_VERIFY(wizard.go_next());
    h.get<ui::LineEdit>("workspaceName").setText("Selected folder");
    h.get<ui::LineEdit>("workspaceDirectory").setText(h.root.string());
    TB_VERIFY(wizard.go_next());
    h.get<ui::ComboBox>("setupKeyboard").select(1);
    TB_VERIFY(wizard.go_next());
    TB_COMPARE(h.window.startup_state(), "onboarding");
    TB_VERIFY(wizard.finish());
    h.settle();
    TB_COMPARE(h.window.startup_state(), "workspace");
    TB_VERIFY(!h.window.top());
    TB_COMPARE(last_workspace(), fs::canonical(h.root));
    TB_COMPARE(h.window.settings().workspace_name, "Selected folder");
    TB_COMPARE(read_settings(h.root).keyboard_preset, "total_commander");

    const auto other = h.temp.path() / "other";
    require_saved(WorkspaceStore::create_workspace(other, "Explicit"));
    h.window.start_session(other);
    TB_COMPARE(h.window.settings().workspace_name, "Explicit");
    remember_workspace(h.temp.path() / "other" / ".." / "workspace");
    h.window.start_session();
    TB_COMPARE(h.window.settings().workspace_name, "Selected folder");
    TB_COMPARE(recent_workspaces().front(), fs::canonical(h.root));
}

TB_TEST(locked_workspace_is_read_only_and_tracks_external_changes) {
    MainWindowHarness h;
    WorkspaceController writer;
    std::string error, id;
    TB_VERIFY2(writer.create_workspace(h.root, "Shared", error), error);
    WorkspaceLock lock;
    TB_VERIFY2(lock.try_acquire(h.root, error), error);
    const auto project = writer.snapshot().projects.begin()->first;
    TB_VERIFY2(writer.create_task(project, "Shared task", id, error), error);
    const auto before = read_settings(h.root).source_hash;
    h.open();
    TB_VERIFY(h.window.is_read_only());
    h.window.select_task(id);
    TB_VERIFY(h.get<ui::LineEdit>("taskTitle").readOnly);
    TB_VERIFY(!h.window.trigger_action("task.trash"));
    h.window.create_task_with_title("Forbidden");
    h.window.toggle_current_completion();
    TB_COMPARE(h.snapshot().tasks.size(), 1u);
    TB_COMPARE(h.current().status, TaskStatus::Todo);
    auto changed = h.current();
    changed.body = "Edited elsewhere";
    require_saved(writer.save_task(changed));
    h.scan_until([&] { return h.current().body == changed.body; });
    TB_COMPARE(h.window.markdown_editor()->markdown(), changed.body);
    TB_VERIFY(h.window.handle_window_close_request());
    TB_COMPARE(read_settings(h.root).source_hash, before);
}

TB_TEST(empty_project_rename_archive_restore_and_diagnostics) {
    MainWindowHarness h;
    h.create();
    h.window.set_filter("project:Inbox");
    TB_VERIFY(h.window.trigger_action("project.rename"));
    control<ui::LineEdit>(h.overlay(), "Name").setText("Release");
    h.overlay().accept();
    TB_COMPARE(h.snapshot().projects.begin()->second.display_name, "Release");
    TB_VERIFY(h.window.trigger_action("project.archive"));
    h.overlay().accept();
    TB_VERIFY(h.snapshot().projects.begin()->second.archived);
    TB_VERIFY(h.window.trigger_action("project.restore"));
    h.overlay().accept();
    h.overlay().accept();
    TB_VERIFY(!WorkspaceScanner{}.scan(h.root).projects.begin()->second.archived);
    h.window.show_diagnostics();
    h.settle();
    TB_COMPARE(h.overlay().heading.accessibleName, "Workspace Diagnostics");
    TB_VERIFY(!control<ui::Button>(h.overlay(), "importDuplicate").states.enabled);
    h.activate("close");
}

TB_TEST(task_creation_completion_status_duplication_trash_and_history) {
    MainWindowHarness h;
    h.create();
    h.activate("task.create");
    control<ui::LineEdit>(h.overlay(), "Title").setText("Parent");
    h.overlay().accept();
    const auto parent = h.current().id;
    h.window.create_subtask_with_title("Child");
    const auto child = h.current().id;
    TB_COMPARE(h.current().parent_id, parent);
    h.window.select_task(parent);
    h.window.change_current_status(TaskStatus::InProgress);
    h.window.toggle_current_completion();
    auto& options = direct_child<ui::VirtualList>(h.overlay().body);
    TB_COMPARE(options.value, "only");
    h.overlay().accept();
    TB_COMPARE(h.current().status, TaskStatus::Done);
    TB_COMPARE(h.snapshot().tasks.at(child).status, TaskStatus::Todo);
    h.window.toggle_current_completion();
    TB_COMPARE(h.current().status, TaskStatus::InProgress);
    h.window.select_task(child);
    h.window.duplicate_current_task();
    const auto copy = h.current().id;
    TB_VERIFY(copy != child);
    TB_COMPARE(h.snapshot().tasks.size(), 3u);
    h.window.trash_current_task();
    TB_VERIFY(!h.snapshot().tasks.contains(copy));
    h.window.undo_workspace(false);
    TB_VERIFY(h.snapshot().tasks.contains(copy));
    h.window.undo_workspace(true);
    TB_VERIFY(!WorkspaceScanner{}.scan(h.root).tasks.contains(copy));
    TB_VERIFY(h.window.trigger_action("task.restore"));
    h.overlay().accept();
    TB_VERIFY(h.snapshot().tasks.contains(copy));
}

TB_TEST(first_subtask_and_center_drop_expand_the_destination) {
    MainWindowHarness h;
    h.create();
    const auto target = h.add("Destination");
    h.window.create_subtask_with_title("Existing");
    TB_VERIFY(h.tree.set_expanded(target, false));
    const auto parent = h.add("New parent");
    TB_VERIFY(h.active().expansion_initialized);
    TB_VERIFY(std::ranges::find(h.active().expanded_task_ids, parent) == h.active().expanded_task_ids.end());
    h.window.create_subtask_with_title("First child");
    const auto child = h.current().id;
    TB_COMPARE(h.current().parent_id, parent);
    TB_VERIFY(h.tree.is_expanded(parent));
    TB_COMPARE(h.tree.current_task_id(), child);
    TB_COMPARE(h.tree.visible_rows().size(), 3u);
    h.drag_onto(child, target);
    TB_COMPARE(h.snapshot().tasks.at(child).parent_id, target);
    TB_VERIFY(h.tree.is_expanded(target));
    TB_COMPARE(h.tree.visible_rows().size(), 4u);
    TB_VERIFY(std::ranges::find(h.active().expanded_task_ids, target) != h.active().expanded_task_ids.end());
    h.drag_onto(target, child);
    TB_VERIFY(h.snapshot().tasks.at(target).parent_id.empty());
    TB_COMPARE(WorkspaceScanner{}.scan(h.root).tasks.at(child).parent_id, target);
}

TB_TEST(tutorial_project_labels_saved_views_and_pinned_tab_survive_workspace_switch) {
    MainWindowHarness h;
    require_saved(WorkspaceStore::create_workspace(h.root, "Learn", true));
    h.open();
    TB_COMPARE(h.current().title, "01 Start here");
    TB_VERIFY(h.window.markdown_editor()->markdown().find("Welcome to TodoBench") != std::string::npos);
    h.tab("Tutorial: waiting");
    auto& filter = h.get<ui::LineEdit>("taskFilter");
    TB_COMPARE(filter.text(), "tag:tutorial status:waiting");
    h.tab("Tutorial / Launch example");
    TB_COMPARE(filter.text(), "project:\"Tutorial / Launch example\"");
    const auto canonical = h.active().filter_expression;
    TB_VERIFY(canonical.find("Launch example") == std::string::npos);
    filter.setText(filter.text() + " status:todo");
    auto& tabs = h.get<ui::TabBar>("workspaceTabs");
    const auto index = tabs.currentIndex();
    h.tab("All Tasks");
    TB_COMPARE(tabs.currentIndex(), 0u);
    TB_VERIFY(h.active().all_tasks);
    TB_VERIFY(!h.window.trigger_action("view.close"));
    tabs.select(index);
    TB_COMPARE(h.active().filter_expression, canonical + " status:todo");
    TB_COMPARE(filter.text(), "project:\"Tutorial / Launch example\" status:todo");
    tabs.select(0);
    const auto count = tabs.tabCount();
    for (size_t i = 1; i < count; ++i)
        tabs.closeRequested.emit("1");
    filter.setText("tag:tutorial");
    const auto other = h.temp.path() / "other";
    require_saved(WorkspaceStore::create_workspace(other, "Other"));
    h.window.open_workspace(other);
    TB_COMPARE(h.window.settings().workspace_name, "Other");
    h.open();
    TB_COMPARE(tabs.tabCount(), 1u);
    TB_COMPARE(filter.text(), "tag:tutorial");
    h.tab("Tutorial");
    TB_COMPARE(tabs.tabCount(), 2u);
}

TB_TEST(project_tab_reused_after_expansion_layout_and_column_changes) {
    MainWindowHarness h;
    h.create();
    h.tab("Inbox");
    const auto parent = h.add("Zulu");
    h.window.create_subtask_with_title("Child");
    TB_VERIFY(h.tree.set_expanded(parent, false));
    const auto other = h.add("Alpha");
    h.activate("tableLayout");
    h.choose("tableColumnsButton", "Tags");
    const auto count = h.window.settings().open_view_tabs.size();
    h.tab("All Tasks");
    h.tab("Inbox");
    TB_COMPARE(h.window.settings().open_view_tabs.size(), count);
    TB_COMPARE(h.tree.layout(), "table");
    TB_VERIFY(!h.tree.is_expanded(parent));
    TB_COMPARE(h.tree.hidden_columns(), std::vector<int>{TaskTreeView::kTagsColumn});
    h.activate("listLayout");
    TB_COMPARE(h.tree.layout(), "list");
    h.choose("sortButton", "Title");
    TB_COMPARE(h.active().sort, TaskSort::Title);
    TB_COMPARE(h.tree.visible_rows().at(0).task_id, other);
    h.activate("tableLayout");
    h.open();
    TB_COMPARE(h.active().sort, TaskSort::Title);
    TB_COMPARE(h.tree.layout(), "table");
    TB_COMPARE(h.tree.hidden_columns(), std::vector<int>{TaskTreeView::kTagsColumn});
    TB_COMPARE(h.tree.visible_rows().size(), 2u);
    TB_COMPARE(h.current().id, other);
}

TB_TEST(saved_views_compare_presentation_and_copy_to_named_tab) {
    MainWindowHarness h;
    h.create();
    const auto parent = h.add("Parent");
    h.window.create_subtask_with_title("Child");
    TB_VERIFY(h.window.handle_window_close_request());
    auto settings = read_settings(h.root);
    settings.saved_views = {{"Default", "status:todo", TaskSort::Due},
                            {"Table", "status:todo", TaskSort::Due, "table", {4, 5}, {parent}, true},
                            {"Equivalent", "status:todo", TaskSort::Due, "table", {5, 4}, {parent}, true},
                            {"Collapsed", "status:todo", TaskSort::Due, "table", {4, 5}, {}, true}};
    std::string error;
    TB_VERIFY2(save_settings(h.root / "settings.json", settings, error), error);

    MainWindowHarness views;
    views.window.open_workspace(h.root);
    views.settle();
    auto& tabs = views.get<ui::TabBar>("workspaceTabs");
    const auto count = tabs.tabCount();
    views.tab("Default");
    TB_VERIFY(views.tree.set_expanded(parent, false));
    views.tab("All Tasks");
    views.tab("Default");
    TB_COMPARE(tabs.tabCount(), count + 1);
    TB_VERIFY(!views.tree.is_expanded(parent));
    TB_VERIFY(views.window.trigger_action("view.open"));
    auto& dialog = views.overlay();
    control<ui::LineEdit>(dialog, "Name").setText("My table");
    auto& list = direct_child<ui::VirtualList>(dialog.body);
    const auto it = std::ranges::find(list.items(), "Saved view: Table", &ui::VirtualList::Item::title);
    TB_VERIFY(it != list.items().end());
    list.select(it - list.items().begin());
    dialog.accept();
    TB_COMPARE(views.active().name, "My table");
    TB_COMPARE(views.tree.layout(), "table");
    TB_VERIFY(views.tree.is_expanded(parent));
    views.tab("Collapsed");
    TB_VERIFY(!views.tree.is_expanded(parent));
    TB_COMPARE(tabs.tabCount(), count + 3);
    views.tab("Equivalent");
    TB_COMPARE(views.active().name, "My table");
    views.tab("Table");
    TB_COMPARE(tabs.tabCount(), count + 3);
}

TB_TEST(daily_tabs_filter_notes_and_reuse_custom_layout) {
    MainWindowHarness h;
    h.create();
    h.add("Review");
    h.source("Need a rare kumquat");
    h.due(ZonedDateTime::from_instant(now_utc(), "UTC").date);
    TB_VERIFY(h.window.flush_pending_edits());
    h.tab("Today");
    TB_COMPARE(h.active().sort, TaskSort::Due);
    TB_COMPARE(h.tree.visible_rows().size(), 1u);
    h.window.set_task_layout("table");
    h.tab("Upcoming");
    TB_VERIFY(h.tree.visible_rows().empty());
    const auto count = h.window.settings().open_view_tabs.size();
    h.tab("Today");
    TB_COMPARE(h.window.settings().open_view_tabs.size(), count);
    TB_COMPARE(h.tree.layout(), "table");
    auto& filter = h.get<ui::LineEdit>("taskFilter");
    filter.setText("kumquat due:today");
    TB_COMPARE(h.tree.visible_rows().size(), 1u);
    filter.setText("banana due:today");
    TB_VERIFY(h.tree.visible_rows().empty());
}

TB_TEST(filter_chips_retire_safely_and_invalid_title_does_not_block_filtering) {
    MainWindowHarness h;
    h.create();
    const auto first = h.add("First");
    const auto second = h.add("Second");
    auto& title = h.get<ui::LineEdit>("taskTitle");
    auto& filter = h.get<ui::LineEdit>("taskFilter");
    title.setText("");
    TB_VERIFY(!h.window.flush_pending_edits());
    h.window.undo_workspace();
    TB_VERIFY(h.snapshot().tasks.contains(second));
    filter.setText("First status:todo");
    TB_COMPARE(h.tree.visible_rows().size(), 1u);
    TB_COMPARE(h.tree.visible_rows().at(0).task_id, first);
    TB_COMPARE(h.window.current_task_id(), second);
    h.settle();
    auto& chip = h.get<ui::Button>("filterChip0");
    nuski::WeakRef<ui::Button> retired(chip);
    chip.activate(h.harness.context());
    // The emitting button must survive its own callback until deferred destruction.
    TB_VERIFY(retired.alive());
    TB_VERIFY(!chip.visible);
    h.settle();
    TB_VERIFY(!retired.alive());
    TB_COMPARE(filter.text(), "status:todo");
    TB_COMPARE(h.tree.visible_rows().size(), 2u);
    filter.setText("status:bogus");
    TB_COMPARE(h.active().filter_expression, "status:todo");
    TB_VERIFY(title.text().empty());
    title.setText("Second");
    h.window.set_filter("First");
    TB_VERIFY(h.window.trigger_action("view.current"));
    TB_VERIFY(filter.text().empty());
    TB_COMPARE(h.tree.current_task_id(), second);
    TB_COMPARE(h.tree.visible_rows().size(), 2u);
}

TB_TEST(autosave_and_undo_shortcuts_respect_text_focus_and_hidden_details) {
    MainWindowHarness h;
    h.create();
    const auto other = h.add("Another");
    const auto id = h.add("Original");
    h.settle();
    auto& context = h.harness.context();
    auto& title = h.get<ui::LineEdit>("taskTitle");
    context.focus(&title);
    title.setText("Updated");
    h.harness.loop().advance(501ms);
    h.settle();
    TB_COMPARE(WorkspaceScanner{}.scan(h.root).tasks.at(id).title, "Updated");
    const win::KeyEvent undo{win::Key::Z, 0, true, false, win::ModCtrl, {}};
    h.window.dispatch_input(undo, context);
    TB_COMPARE(h.current().title, "Updated");
    context.focus(&h.tree);
    h.window.dispatch_input(undo, context);
    TB_COMPARE(h.current().title, "Original");
    h.window.dispatch_input(win::KeyEvent{win::Key::Y, 0, true, false, win::ModCtrl, {}}, context);
    TB_COMPARE(h.current().title, "Updated");
    h.activate("closeDetailsButton");
    h.window.select_task(other);
    h.window.toggle_current_completion();
    TB_VERIFY(!h.window.settings().details_visible);
    h.window.dispatch_input(win::KeyEvent{win::Key::Return, 0, true, false, win::ModNone, {}}, context);
    TB_VERIFY(h.window.settings().details_visible);
    TB_COMPARE(h.current().id, other);
}

void add_reminder(MainWindowHarness& h, int minutes) {
    h.activate("scheduleReminders");
    auto& reminders = h.overlay<RemindersEditorDialog>();
    reminders.add_reminder(minutes);
    reminders.try_save();
    TB_VERIFY(!h.window.top());
}

TB_TEST(details_edit_metadata_schedule_and_recurring_history) {
    MainWindowHarness h;
    h.create();
    const auto id = h.add("Draft");
    h.get<ui::LineEdit>("taskTitle").setText("Review");
    h.get<ui::ComboBox>("taskPriority").select(static_cast<size_t>(Priority::High));
    h.get<ui::ComboBox>("taskStatus").select(static_cast<size_t>(TaskStatus::Waiting));
    TB_COMPARE(h.current().title, "Review");
    TB_COMPARE(h.current().priority, Priority::High);
    TB_COMPARE(h.current().status, TaskStatus::Waiting);
    h.activate("scheduleReminders");
    auto& guard = h.overlay();
    TB_COMPARE(direct_child<ui::TextEdit>(guard.body).text(), "Set a due date before adding reminders.");
    h.activate("close");
    h.activate("taskTagsButton");
    h.overlay<ui::LineEdit>().setText(" Release, qa, RELEASE ");
    h.overlay<ui::LineEdit>().enterPressed.emit();
    TB_VERIFY(!h.window.top());
    const CivilDate date{2035, 4, 7};
    h.due(date);
    h.activate("taskDueButton");
    auto& picker = h.overlay<CalendarPicker>();
    picker.step_month(1);
    TB_COMPARE(picker.selected_date(), date);
    TB_VERIFY(h.window.close(h.harness.context()));
    h.activate("scheduleRecurrence");
    h.activate("recurrence_editor/enabled");
    h.overlay<RecurrenceEditorDialog>().try_save();
    add_reminder(h, 30);
    h.source("- [x] Ready\n");
    TB_VERIFY(h.window.flush_pending_edits());
    const auto saved = WorkspaceScanner{}.scan(h.root).tasks.at(id);
    TB_COMPARE(saved.tags, (std::vector<std::string>{"release", "qa"}));
    TB_COMPARE(saved.due_yaml, date.format_iso_date());
    TB_VERIFY(recurrence_enabled(saved.recurrence_yaml));
    TB_COMPARE(parse_reminder_edit_items(saved.reminders_yaml).at(0).minutes_before, 30);
    TB_COMPARE(h.tree.visible_rows().at(0).priority, Priority::High);
    h.window.toggle_current_completion();
    TB_COMPARE(h.current().due_yaml, date.add_days(1).format_iso_date());
    auto& editor = *h.window.markdown_editor();
    editor.set_active_tab(2);
    h.settle();
    auto& history = h.get<MarkdownHistoryView>("markdownHistory");
    TB_COMPARE(history.entry_count(), 1u);
    history.select_entry(0);
    history.set_show_diff(false);
    history.set_find_query("Ready");
    TB_VERIFY(history.find_match_count() > 0);
    const auto body = editor.markdown();
    editor.insert_bold();
    TB_COMPARE(editor.markdown(), body);
    TB_VERIFY(!editor.is_dirty());
}

TB_TEST(stale_reminder_editor_cannot_modify_another_task_after_external_deletion) {
    MainWindowHarness h;
    h.create();
    const auto survivor = h.add("Keep");
    h.due({2035, 5, 1});
    const auto removed = h.add("Remove");
    h.due({2035, 5, 2});
    TB_VERIFY(h.window.flush_pending_edits());
    h.activate("scheduleReminders");
    auto& dialog = h.overlay<RemindersEditorDialog>();
    dialog.add_reminder(15);
    h.erase_externally(removed);
    TB_VERIFY(h.window.current_task_id().empty());
    h.window.select_task(survivor);
    TB_VERIFY(h.window.top() == &dialog);
    dialog.try_save();
    TB_VERIFY(h.window.flush_pending_edits());
    TB_VERIFY(parse_reminder_edit_items(h.current().reminders_yaml).empty());
    TB_COMPARE(h.get<ui::Button>("scheduleReminders").accessibleName, "Reminders…");
    const auto disk = WorkspaceScanner{}.scan(h.root);
    TB_VERIFY(!disk.tasks.contains(removed));
    TB_VERIFY(parse_reminder_edit_items(disk.tasks.at(survivor).reminders_yaml).empty());
}

TB_TEST(markdown_visual_source_and_attachment_links_follow_a_rename) {
    MainWindowHarness h;
    h.create();
    const auto id = h.add("Original");
    const auto old_dir = fs::path(h.current().source_path).parent_path();
    auto& editor = *h.window.markdown_editor();
    h.source("- [ ] Review\n\n");
    editor.set_active_tab(0);
    h.settle();
    TB_VERIFY(editor.visual_supported());
    auto& visual = h.get<MarkdownVisualView>("markdownVisual");
    TB_VERIFY(visual.toggle_checkbox_at_byte(3));
    TB_COMPARE(editor.markdown(), "- [x] Review\n\n");
    editor.set_active_tab(1);
    auto& source = h.get<ui::TextEdit>("markdownSource");
    TB_COMPARE(source.text(), editor.markdown());
    source.select(source.text().size(), source.text().size());
    const gfx::Image pixel{1, 1, {20, 110, 230, 255}};
    TB_VERIFY(editor.paste_image(pixel));
    TB_VERIFY(editor.is_dirty());
    TB_VERIFY(h.window.flush_pending_edits());
    auto& files = h.get<ui::VirtualList>("attachmentsList");
    TB_COMPARE(files.items().size(), 1u);
    const fs::path old_file(files.items().at(0).key);
    TB_VERIFY(fs::is_regular_file(old_file));
    const auto relative = old_file.lexically_relative(old_dir);
    const auto notes = editor.markdown();
    TB_VERIFY(notes.find(relative.generic_string()) != std::string::npos);

    const auto referrer = h.add("Reference");
    const auto ref_dir = fs::path(h.current().source_path).parent_path();
    h.source("[Evidence](" + old_file.lexically_relative(ref_dir).generic_string() + ")");
    h.window.select_task(id);
    h.get<ui::LineEdit>("taskTitle").setText("Renamed");
    h.window.set_task_layout("table");
    h.window.set_task_layout("list");
    h.settle();
    const auto saved = WorkspaceScanner{}.scan(h.root);
    const auto& task = saved.tasks.at(id);
    const auto new_file = fs::path(task.source_path).parent_path() / relative;
    TB_COMPARE(task.title, "Renamed");
    TB_COMPARE(task.body, notes);
    TB_COMPARE(editor.markdown(), notes);
    TB_VERIFY(!editor.is_dirty());
    TB_VERIFY(!fs::exists(old_file));
    TB_COMPARE(fs::path(files.items().at(0).key), new_file);
    TB_VERIFY(fs::is_regular_file(new_file));
    TB_COMPARE(saved.tasks.at(referrer).body,
               "[Evidence](" + new_file.lexically_relative(ref_dir).generic_string() + ")");
}

void select_theme(SettingsDialog& dialog, std::string_view name) {
    const auto& presets = theme_presets();
    const auto found = std::ranges::find(presets, name, &ThemePreset::id);
    TB_VERIFY(found != presets.end());
    control<ui::ComboBox>(dialog, "themePreset").select(found - presets.begin());
    TB_COMPARE(dialog.working_settings().theme, name);
}

// Applying the dialog also writes a platform login item. Isolate it on XDG
// desktops and exercise the application signal directly on other platforms.
struct SettingsScope {
#if defined(__linux__) || defined(__FreeBSD__)
    tb::test::TempDir config;
    std::optional<std::string> previous;
    SettingsScope() {
        if (const auto* value = std::getenv("XDG_CONFIG_HOME")) previous = value;
        TB_COMPARE(setenv("XDG_CONFIG_HOME", fs::absolute(config.path()).c_str(), 1), 0);
    }
    ~SettingsScope() {
        if (previous)
            setenv("XDG_CONFIG_HOME", previous->c_str(), 1);
        else
            unsetenv("XDG_CONFIG_HOME");
    }

    void apply(SettingsDialog& dialog) {
        const bool applied = dialog.try_apply();
        TB_VERIFY2(applied, control<ui::Label>(dialog, "settingsDialog/error").accessibleName);
    }
#else
    void apply(SettingsDialog& dialog) {
        dialog.settingsApplied.emit(dialog.working_settings());
        dialog.accept();
    }
#endif
};

TB_TEST(settings_apply_theme_density_and_shortcuts_and_keep_empty_rule_list) {
    SettingsScope scope;
    MainWindowHarness h;
    h.create();
    auto& keys = *h.get<ui::Button>("function/task.create").parent();
    TB_VERIFY(!keys.visible);
    const auto before = h.window.settings().source_hash;
    h.window.open_settings(true);
    select_theme(h.overlay<SettingsDialog>(), "brown");
    h.activate("settingsDialog/cancel");
    TB_COMPARE(h.window.settings().source_hash, before);
    TB_COMPARE(h.window.settings().theme, "system");
    h.settle();

    h.window.open_settings();
    auto& dialog = h.overlay<SettingsDialog>();
    h.get<ui::ComboBox>("settingsDialog/density").select(1);
    h.get<ui::ComboBox>("settingsDialog/keyboardPreset").select(1);
    select_theme(dialog, "dark");
    h.get<ui::TabBar>("settingsDialog/tabs").select(2);
    const auto count = dialog.working_settings().formatting_rules.size();
    TB_VERIFY(count > 0);
    for (size_t i = 0; i < count; ++i)
        h.activate("settingsDialog/ruleRemove");
    TB_VERIFY(dialog.working_settings().formatting_rules.empty());
    scope.apply(dialog);
    h.settle();
    TB_COMPARE(h.window.settings().theme, "dark");
    TB_COMPARE(h.window.settings().density, "compact");
    TB_COMPARE(h.window.settings().keyboard_preset, "total_commander");
    TB_VERIFY(keys.visible);
    TB_COMPARE(h.window.actions().find("task.duplicate")->key, win::Key::F5);
    TB_VERIFY(h.window.settings().formatting_rules.empty());
    const auto saved = read_settings(h.root);
    TB_COMPARE(saved.theme, "dark");
    TB_COMPARE(saved.density, "compact");
    TB_COMPARE(saved.keyboard_preset, "total_commander");
    TB_VERIFY(saved.formatting_rules.empty());

    h.window.open_settings();
    auto& reopened = h.overlay<SettingsDialog>();
    TB_VERIFY(reopened.working_settings().formatting_rules.empty());
    control<ui::ComboBox>(reopened, "settingsDialog/keyboardPreset").select(0);
    scope.apply(reopened);
    TB_VERIFY(!keys.visible);
    TB_COMPARE(h.window.actions().find("workspace.refresh")->key, win::Key::F5);
    TB_COMPARE(read_settings(h.root).keyboard_preset, "browser");
}

std::string overdue_task(MainWindowHarness& h, const std::string& title) {
    const auto id = h.add(title);
    h.due({2020, 1, 2});
    add_reminder(h, 10);
    TB_VERIFY(h.window.flush_pending_edits());
    return id;
}

TB_TEST(settings_apply_keeps_live_reminder_delivery_and_source_hash) {
    SettingsScope scope;
    MainWindowHarness h;
    h.create();
    overdue_task(h, "Check mail");
    TB_VERIFY(h.window.settings().delivered_reminder_keys.empty());
    h.window.open_settings();
    auto& dialog = h.overlay<SettingsDialog>();
    const auto original = dialog.working_settings().source_hash;
    select_theme(dialog, "brown");
    h.window.check_reminders();
    const auto delivered = h.window.settings().delivered_reminder_keys;
    TB_COMPARE(delivered.size(), 1u);
    TB_VERIFY(original != h.window.settings().source_hash);
    TB_COMPARE(h.window.settings().source_hash, read_settings(h.root).source_hash);
    scope.apply(dialog);
    const auto persisted = read_settings(h.root);
    TB_COMPARE(persisted.theme, "brown");
    TB_COMPARE(persisted.delivered_reminder_keys, delivered);
    TB_COMPARE(h.window.settings().delivered_reminder_keys, delivered);
    TB_COMPARE(h.window.settings().source_hash, persisted.source_hash);
    TB_VERIFY(fs::is_empty(h.root / ".todobench" / "conflicts"));
}

TB_TEST(inbox_revalidates_stale_rows_and_opens_snoozes_and_dismisses_survivors) {
    MainWindowHarness h;
    h.create();
    const auto removed = overdue_task(h, "Removed");
    const auto keep = overdue_task(h, "Open me");
    overdue_task(h, "Another");
    h.window.check_reminders();
    TB_COMPARE(h.window.settings().delivered_reminder_keys.size(), 3u);
    h.settle();
    h.window.show_reminder_inbox();
    auto& list = control<ui::VirtualList>(h.overlay(), "pendingReminders");
    TB_COMPARE(list.items().size(), 3u);
    auto select = [&](std::string_view title) {
        const auto it = std::ranges::find(list.items(), title, &ui::VirtualList::Item::title);
        TB_VERIFY2(it != list.items().end(), title);
        list.select(it - list.items().begin());
    };
    select("Removed");
    h.erase_externally(removed, false);
    h.activate("Dismiss");
    TB_VERIFY(h.window.settings().dismissed_reminder_keys.empty());
    select("Open me");
    h.activate("Open task");
    TB_COMPARE(h.window.current_task_id(), keep);
    TB_VERIFY(h.window.settings().details_visible);
    h.window.show_reminder_inbox();
    auto& pending = control<ui::VirtualList>(h.overlay(), "pendingReminders");
    TB_COMPARE(pending.items().size(), 2u);
    const auto snoozed = pending.value;
    h.activate("Snooze…");
    auto& choices = direct_child<ui::VirtualList>(h.overlay().body);
    TB_COMPARE(choices.value, "10");
    h.overlay().accept();
    TB_VERIFY(h.window.settings().snoozed_reminder_until.contains(snoozed));
    auto& remaining = control<ui::VirtualList>(h.overlay(), "pendingReminders");
    TB_COMPARE(remaining.items().size(), 1u);
    const auto dismissed = remaining.value;
    h.activate("Dismiss");
    TB_VERIFY(remaining.items().empty());
    TB_VERIFY(!control<ui::Button>(h.overlay(), "Dismiss").states.enabled);
    h.activate("close");
    h.open();
    h.window.show_reminder_inbox();
    TB_VERIFY(control<ui::VirtualList>(h.overlay(), "pendingReminders").items().empty());
    TB_VERIFY(h.window.settings().snoozed_reminder_until.contains(snoozed));
    TB_COMPARE(h.window.settings().dismissed_reminder_keys, std::vector<std::string>{dismissed});
}

TB_TEST(missed_reminders_survive_reopening_until_dismissed) {
    MainWindowHarness h;
    h.create();
    overdue_task(h, "Missed");
    h.open();
    TB_COMPARE(h.window.settings().delivered_reminder_keys.size(), 1u);
    h.open();
    TB_VERIFY(h.window.trigger_action("task.reminders"));
    const auto& rows = control<ui::VirtualList>(h.overlay(), "pendingReminders").items();
    TB_COMPARE(rows.size(), 1u);
    TB_COMPARE(rows.at(0).title, "Missed");
    h.activate("Dismiss");
    TB_VERIFY(rows.empty());
    TB_COMPARE(read_settings(h.root).dismissed_reminder_keys.size(), 1u);
}

void conflict_case(ConflictResolution resolution, std::string_view button, std::string_view expected) {
    MainWindowHarness h;
    h.create();
    const auto other = h.add("Unrelated");
    const auto id = h.add("Conflict");
    h.source("local notes");
    h.get<ui::ComboBox>("taskPriority").select(static_cast<size_t>(Priority::Urgent));
    auto external = h.current();
    external.body = "disk notes";
    require_saved(WorkspaceStore(h.root).save_task(external));
    if (resolution == ConflictResolution::UseDisk) {
        h.scan_until([&] { return h.window.top() != nullptr; });
    } else {
        TB_VERIFY(!h.window.flush_pending_edits());
    }
    TB_COMPARE(h.overlay().heading.accessibleName, "This task also changed in the folder");
    TB_VERIFY(!h.window.handle_window_close_request());
    TB_VERIFY(!h.quit);
    h.activate("cancel");
    TB_VERIFY(!h.window.top());
    TB_COMPARE(h.window.markdown_editor()->markdown(), "local notes");
    h.window.select_task(other);
    TB_COMPARE(h.window.current_task_id(), id);
    TB_COMPARE(WorkspaceScanner{}.scan(h.root).tasks.at(id).body, "disk notes");
    auto& merged = direct_child<ui::TextEdit>(h.overlay().body);
    TB_VERIFY(!merged.readOnly);
    if (resolution == ConflictResolution::UseMerged) merged.setText("merged notes");
    h.activate(button);
    h.settle();
    TB_VERIFY(!h.window.top());
    TB_VERIFY(h.window.flush_pending_edits());
    TB_COMPARE(h.window.markdown_editor()->markdown(), expected);
    const auto saved = WorkspaceScanner{}.scan(h.root).tasks.at(id);
    TB_COMPARE(saved.body, expected);
    TB_COMPARE(saved.priority,
               resolution == ConflictResolution::UseDisk ? external.priority : Priority::Urgent);
    TB_VERIFY(h.window.handle_window_close_request());
    TB_VERIFY(h.quit);
}

TB_TEST(external_scan_conflict_keep_disk) {
    conflict_case(ConflictResolution::UseDisk, "Keep disk", "disk notes");
}

TB_TEST(save_conflict_keep_local) {
    conflict_case(ConflictResolution::UseLocal, "Keep local", "local notes");
}

TB_TEST(save_conflict_save_merged) {
    conflict_case(ConflictResolution::UseMerged, "Save merged", "merged notes");
}

TB_TEST(transfer_vetoes_close_and_clean_quit_persists_draft_and_view) {
    MainWindowHarness h;
    h.create();
    const auto id = h.add("Persist me");
    h.window.export_as_mdbase();
    TB_VERIFY(!h.window.handle_window_close_request());
    TB_VERIFY(!h.quit);
    h.overlay<MdbaseExportDialog>().reject();
    h.window.import_from_mdbase();
    h.window.quit_application();
    TB_VERIFY(!h.quit);
    h.overlay<MdbaseImportWizard>().reject();
    h.window.set_filter("Persist");
    h.source("Last edit");
    TB_VERIFY(h.window.handle_window_close_request());
    TB_VERIFY(h.quit);
    TB_COMPARE(WorkspaceScanner{}.scan(h.root).tasks.at(id).body, "Last edit");
    const auto settings = read_settings(h.root);
    TB_COMPARE(settings.open_view_tabs.at(0).filter_expression, "Persist");
    TB_COMPARE(settings.open_view_tabs.at(0).selected_task_id, id);
    WorkspaceLock lock;
    std::string error;
    TB_VERIFY2(lock.try_acquire(h.root, error), error);
}

void verify_render(const MainWindowHarness& h) {
    const auto& bridge = h.harness.bridge();
    const auto& frame = bridge.pixels();
    TB_VERIFY(bridge.hasCoherentPixels());
    TB_COMPARE(frame.width(), bridge.viewportWidth());
    TB_COMPARE(frame.height(), bridge.viewportHeight());
    const auto bytes = frame.pixels();
    TB_COMPARE(bytes.size(), size_t(frame.width()) * frame.height() * 4);
    TB_VERIFY(!bytes.empty());
    size_t varied = 0;
    for (size_t i = 0; i < bytes.size(); i += 4) {
        if (bytes[i + 3] && (bytes[i] != bytes[0] || bytes[i + 1] != bytes[1] || bytes[i + 2] != bytes[2]))
            ++varied;
    }
    TB_VERIFY(varied > bytes.size() / 400);
}

void seed_large_workspace(const fs::path& root, int count) {
    require_saved(WorkspaceStore::create_workspace(root, "Large workspace"));
    const auto snapshot = WorkspaceScanner{}.scan(root);
    TB_COMPARE(snapshot.projects.size(), 1u);
    const auto& project = snapshot.projects.begin()->second;
    const auto tasks = fs::path(project.source_path).parent_path() / "tasks";
    for (int index = 0; index < count; ++index) {
        TaskRecord task;
        task.id = nuski::core::uuidV4();
        task.project_id = project.id;
        task.title = "Task " + std::to_string(index);
        task.order = (index + 1) * 1024;
        task.body = std::string(512, 'x');
        task.created_at = "2026-09-22T09:00:00Z";
        task.updated_at = task.created_at;
        task.revision = task.id;
        const auto folder = tasks / std::to_string(index);
        fs::create_directories(folder / "assets");
        std::ofstream markdown(folder / "task.md", std::ios::binary);
        std::ofstream attachment(folder / "assets" / "file.bin", std::ios::binary);
        TB_VERIFY(markdown << serialize_task_markdown(task));
        TB_VERIFY(attachment << std::string(1024, 'a'));
    }
}

TB_TEST(large_workspace_1500_tasks_and_attachments_render_filter_and_edit) {
    MainWindowHarness h;
    seed_large_workspace(h.root, 1500);
    h.open();
    TB_VERIFY(h.snapshot().diagnostics.empty());
    TB_COMPARE(h.tree.visible_rows().size(), 1500u);
    const auto unchanged = h.tree.visible_rows().at(1).task_id;
    TB_VERIFY(h.tree.visible_row_range().second < 1500u);
    verify_render(h);
    h.window.set_filter("1499");
    h.settle();
    TB_COMPARE(h.tree.visible_rows().size(), 1u);
    TB_COMPARE(h.tree.visible_rows().at(0).title, "Task 1499");
    h.window.select_task(h.tree.visible_rows().at(0).task_id);
    TB_COMPARE(h.get<ui::VirtualList>("attachmentsList").items().size(), 1u);
    h.source("Changed notes");
    TB_VERIFY(h.window.flush_pending_edits());
    h.window.clear_filter();
    for (auto layout : {"table", "list"}) {
        h.window.set_task_layout(layout);
        h.settle();
        TB_COMPARE(h.tree.layout(), layout);
        TB_COMPARE(h.tree.visible_rows().size(), 1500u);
        TB_COMPARE(h.tree.visible_rows().at(1).task_id, unchanged);
        TB_COMPARE(h.current().body, "Changed notes");
        TB_VERIFY(h.tree.max_scroll_y() > 0);
        h.tree.scroll_to(0, h.tree.max_scroll_y());
        h.settle();
        if (h.tree.scroll_y() < h.tree.max_scroll_y()) {
            h.tree.scroll_to(0, h.tree.max_scroll_y());
            h.settle();
        }
        TB_COMPARE(h.tree.visible_row_range().second, 1500u);
        verify_render(h);
    }
}

std::uint8_t straight_channel(unsigned channel, unsigned alpha) {
    if (alpha == 0) return 0;
    return static_cast<std::uint8_t>(std::min(255u, (channel * 255u + alpha / 2u) / alpha));
}

gfx::Image straight_rgba(const gfx::SoftwareBackend& frame) {
    const auto bytes = frame.pixels();
    const bool bgra = frame.format() == gfx::FramebufferFormat::BGRA8;
    gfx::Image image{frame.width(), frame.height(), std::vector<std::uint8_t>(bytes.size())};
    for (size_t i = 0; i < bytes.size(); i += 4) {
        const auto alpha = bytes[i + 3];
        image.pixels[i] = straight_channel(bytes[i + (bgra ? 2 : 0)], alpha);
        image.pixels[i + 1] = straight_channel(bytes[i + 1], alpha);
        image.pixels[i + 2] = straight_channel(bytes[i + (bgra ? 0 : 2)], alpha);
        image.pixels[i + 3] = alpha;
    }
    return image;
}

void export_png(const gfx::SoftwareBackend& frame, const std::string& filename) {
    const auto* directory = std::getenv("TODOBENCH_SCREENSHOT_DIR");
    if (!directory || !*directory) return;
    fs::create_directories(directory);
    const auto path = fs::path(directory) / filename;
    const auto png = gfx::encodePng(straight_rgba(frame));
    TB_VERIFY2(!png.empty(), filename);
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    output.close();
    TB_VERIFY2(output.good(), path.string());
}

void audit_frame(MainWindowHarness& h, const std::string& filename, std::string_view expected) {
    h.settle();
    verify_render(h);
    const auto& bridge = h.harness.bridge();
    const auto snapshot = bridge.committedSnapshot();
    TB_VERIFY(snapshot);
    TB_VERIFY(snapshot->find(snapshot->rootId));
    const auto node = std::ranges::find(snapshot->nodes, expected, &ui::A11yNode::semanticId);
    TB_VERIFY2(node != snapshot->nodes.end(), expected);
    TB_VERIFY2(!node->clippedBounds.empty(), expected);
    const auto revision = bridge.drawRevision();
    const auto digest = bridge.frameDigest();
    const auto report = h.harness.auditPassive();
    TB_VERIFY2(!report.incomplete, report.incompleteReason);
    TB_COMPARE(bridge.drawRevision(), revision);
    TB_COMPARE(bridge.frameDigest(), digest);
    TB_VERIFY(bridge.committedSnapshot() == snapshot);
    if (!report.passed) {
        std::cout << filename << " passive audit reported " << report.violations.size() << " findings\n";
        for (const auto& issue : report.violations) {
            std::cout << "  " << issue.audit << " " << issue.semanticId << " " << issue.message << '\n';
        }
    }
    export_png(bridge.pixels(), filename);
}

TB_TEST(team_workspace_visual_audit_and_screenshots) {
    MainWindowHarness h;
    WorkspaceRecipe recipe;
    recipe.name = "Team";
    recipe.workflow = "team";
    require_saved(create_sample_workspace(h.root, recipe));
    h.open();
    TB_VERIFY(!h.tree.visible_rows().empty());
    TB_VERIFY(!h.current().body.empty());
    auto& editor = *h.window.markdown_editor();
    editor.set_active_tab(0);
    TB_VERIFY(editor.visual_supported());
    TB_COMPARE(editor.markdown(), h.current().body);
    h.window.set_task_layout("list");
    std::vector<std::uint64_t> digests;
    for (const std::string theme : {"light", "dark", "brown", "paper"}) {
        h.window.set_theme(theme);
        TB_COMPARE(h.window.settings().theme, theme);
        TB_COMPARE(h.harness.context().theme.window, theme_palette(theme, {}, system_theme_palette()).window);
        audit_frame(h, "team-" + theme + ".png", "markdownVisual");
        const auto digest = h.harness.bridge().frameDigest();
        TB_VERIFY(std::ranges::find(digests, digest) == digests.end());
        digests.push_back(digest);
    }
    h.window.set_theme("light");
    h.window.set_task_layout("table");
    TB_COMPARE(h.tree.layout(), "table");
    audit_frame(h, "team-table.png", "taskTree");
    h.window.open_settings();
    audit_frame(h, "settings-dialog.png", "settingsDialog");
    h.overlay<SettingsDialog>().reject();
    h.window.show_onboarding();
    TB_COMPARE(h.window.startup_state(), "onboarding");
    audit_frame(h, "onboarding-wizard.png", "onboardingWizard");
    h.overlay<OnboardingWizard>().reject();
    TB_COMPARE(h.window.startup_state(), "workspace");
}

void capture_sample_workflow(const std::string& workflow, const std::string& name,
                             const std::string& filename) {
    MainWindowHarness h;
    WorkspaceRecipe recipe;
    recipe.name = name;
    recipe.workflow = workflow;
    require_saved(create_sample_workspace(h.root, recipe));
    h.open();
    TB_VERIFY(!h.tree.visible_rows().empty());
    TB_VERIFY(!h.current().body.empty());
    auto& editor = *h.window.markdown_editor();
    editor.set_active_tab(0);
    TB_VERIFY(editor.visual_supported());
    h.window.set_task_layout("list");
    h.window.set_theme("light");
    audit_frame(h, filename, "markdownVisual");
}

TB_TEST(sample_workflow_screenshots) {
    capture_sample_workflow("simple", "Everyday", "everyday.png");
    capture_sample_workflow("home", "Moving home", "home.png");
}
} // namespace

TB_TEST_MAIN()
