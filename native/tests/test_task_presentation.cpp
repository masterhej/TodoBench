// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/task_presentation.h"
#include <nuski/agent/test_harness.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/text_controls.h>
#include <cstdlib>
#include <fstream>
#include <nuski/gfx/image.h>

using namespace todobench;
namespace ui = nuski::ui;
using nuski::agent::AgentHarness;

static nuski::gfx::FontFace load_test_font() {
    auto font = nuski::gfx::defaultSystemFont();
    TB_VERIFY(font);
    return nuski::gfx::FontFace::loadFile(font->path, font->face_index).value();
}

using nuski::gfx::Image;
static Image straight_image(const nuski::gfx::SoftwareBackend& frame) {
    auto bytes = frame.pixels();
    Image result{frame.width(), frame.height(), {bytes.begin(), bytes.end()}};
    auto& pixels = result.pixels;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        if (frame.format() == nuski::gfx::FramebufferFormat::BGRA8)
            std::swap(pixels[i], pixels[i + 2]);
        unsigned alpha = pixels[i + 3];
        for (unsigned c = 0; c < 3; ++c)
            pixels[i + c] = alpha ? std::min(255u, (pixels[i + c] * 255u + alpha / 2) / alpha) : 0;
    }
    return result;
}
static void screenshot(AgentHarness& host, const std::string& name) {
    TB_VERIFY(host.settle());
    const char* folder = std::getenv("TODOBENCH_PRESENTATION_SCREENSHOTS");
    if (!folder || !*folder)
        return;
    std::filesystem::create_directories(folder);
    auto data = nuski::gfx::encodePng(straight_image(host.bridge().pixels()));
    TB_VERIFY(!data.empty());
    std::ofstream out(std::filesystem::path(folder) / name, std::ios::binary);
    TB_VERIFY(out.write(reinterpret_cast<const char*>(data.data()), data.size()));
}

using namespace nuski::window;
using nuski::gfx::RectF;
namespace {
WorkspaceSnapshot snapshot_with_tasks() {
    WorkspaceSnapshot snapshot;
    snapshot.projects["work"].id = "work";
    snapshot.projects["work"].display_name = "Work";
    TaskRecord parent;
    parent.id = "parent";
    parent.project_id = "work";
    parent.title =
        "A deliberately long task title that must wrap without letting its metadata take title space";
    parent.status = TaskStatus::InProgress;
    parent.priority = Priority::High;
    parent.tags = {"release", "desktop"};
    parent.due_yaml = "2026-09-12";
    snapshot.tasks.emplace(parent.id, parent);
    TaskRecord child;
    child.id = "child";
    child.project_id = "work";
    child.parent_id = parent.id;
    child.title = "Child";
    child.status = TaskStatus::Done;
    snapshot.tasks.emplace(child.id, child);
    return snapshot;
}

struct DenseTree {
    WorkspaceSnapshot snapshot;
    std::vector<TaskRecord> branch;
};

DenseTree dense_tree() {
    DenseTree result;
    result.snapshot.projects["work"].id = "work";
    result.snapshot.projects["work"].display_name = "Work";
    TaskRecord root;
    root.id = "deep-0";
    root.project_id = "work";
    root.title =
        "A long title that must wrap cleanly while a large amount of secondary information stays below it";
    root.status = TaskStatus::InProgress;
    root.priority = Priority::Urgent;
    root.due_yaml = "2026-09-12";
    for (int index = 0; index < 40; ++index)
        root.tags.push_back("tag" + std::to_string(index));
    result.snapshot.tasks.emplace(root.id, root);
    result.branch.push_back(root);
    for (int depth = 1; depth <= 8; ++depth) {
        TaskRecord child;
        child.id = "deep-" + std::to_string(depth);
        child.project_id = "work";
        child.parent_id = result.branch.back().id;
        child.title =
            "Nested task " + std::to_string(depth) + " remains reachable after resizing and changing layouts";
        child.status = depth == 8 ? TaskStatus::Waiting : TaskStatus::Todo;
        result.snapshot.tasks.emplace(child.id, child);
        result.branch.push_back(child);
    }
    return result;
}

struct Tree {
    WorkspaceSnapshot snapshot = snapshot_with_tasks();
    AgentHarness host;
    TaskTreeView& view;
    tb::test::SignalRecorder<std::string> completed, details;
    tb::test::SignalRecorder<std::string, RectF> menus;
    nuski::ScopedConnection complete = completed.connect(view.completionRequested);
    nuski::ScopedConnection detail = details.connect(view.detailsRequested);
    nuski::ScopedConnection menu = menus.connect(view.menuRequested);
    explicit Tree(unsigned width = 440, unsigned height = 240)
        : host(std::make_unique<TaskTreeView>(), load_test_font(), width, height),
          view(dynamic_cast<TaskTreeView&>(host.root())) {
        reload();
        TB_VERIFY(host.settle());
    }
    void reload(const Settings& settings = {}) {
        view.set_tree({&snapshot.tasks.at("parent")}, {{"parent", {&snapshot.tasks.at("child")}}}, settings,
                      snapshot);
    }
    void click(RectF rect, uint8_t count = 1) {
        auto& ctx = host.context();
        PointerButtonEvent event{
            rect.x + rect.width / 2, rect.y + rect.height / 2, MouseButton::Left, true, 0, count};
        TB_VERIFY(view.onPointer(event, ctx));
        event.pressed = false;
        view.onPointer(event, ctx);
    }
    void key(Key key, uint8_t mods = 0) { view.onKey({key, 0, true, false, mods, {}}, host.context()); }
    void actions() {
        view.scroll_to(0, 0);
        click(view.completion_rect(0));
        click(view.menu_rect(0));
    }
};
bool magenta(const Image& image) {
    for (size_t i = 0; i < image.pixels.size(); i += 4) {
        if (image.pixels[i] > 240 && image.pixels[i + 1] < 30 && image.pixels[i + 2] > 240 &&
            image.pixels[i + 3] > 240)
            return true;
    }
    return false;
}
} // namespace
TB_TEST(rowsKeepTaskIdentityAndContentFirstMetadata) {
    Tree t;
    t.view.set_tree({&t.snapshot.tasks.at("parent")}, {}, {}, t.snapshot, "work");
    const auto& row = t.view.visible_rows().at(0);
    TB_COMPARE(TaskTreeView::kColumnCount, 6);
    TB_COMPARE(row.task_id, "parent");
    TB_COMPARE(row.progress.total, 1);
    TB_VERIFY(row.metadata_line.find("Status: In progress") != std::string::npos);
    TB_VERIFY(row.metadata_line.find("Priority: High") != std::string::npos);
    TB_VERIFY(row.metadata_line.find("Project: Work") == std::string::npos);
    TB_VERIFY(row.accessible_name.find("In progress") != std::string::npos);
}
TB_TEST(projectIconsRenderInBothLayouts) {
    tb::test::TempDir temp;
    auto path = temp.path() / "icon.png";
    Image icon{16, 16, std::vector<uint8_t>(16 * 16 * 4, 255)};
    for (size_t i = 1; i < icon.pixels.size(); i += 4)
        icon.pixels[i] = 0;
    auto data = nuski::gfx::encodePng(icon);
    TB_VERIFY(!data.empty());
    TB_VERIFY(
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), data.size()));
    Settings settings;
    settings.project_icons["work"] = path.string();
    Tree t(520, 180);
    t.reload(settings);
    for (auto layout : {"list", "table"}) {
        t.view.set_layout(layout);
        TB_VERIFY(t.host.settle());
        TB_VERIFY2(magenta(straight_image(t.host.bridge().pixels())), layout);
    }
}
TB_TEST(listHasSeparateCompletionAndMenuTargets) {
    Tree t;
    TB_VERIFY(t.view.row_bounds(0).height > 34);
    t.actions();
    TB_COMPARE(t.completed.count(), 1u);
    TB_COMPARE(t.menus.count(), 1u);
    TB_COMPARE(std::get<0>(t.completed.at(0)), "parent");
    TB_COMPARE(std::get<0>(t.menus.at(0)), "parent");
}
TB_TEST(keyboardRequestsDetailsWithoutChangingExpansion) {
    Tree t;
    t.view.set_current_task_id("parent");
    t.key(Key::Return);
    TB_COMPARE(t.details.count(), 1u);
    TB_VERIFY(t.view.is_expanded("parent"));
    t.view.set_completion_key_enabled(false);
    t.key(Key::Space);
    TB_VERIFY(t.completed.empty());
    t.view.set_completion_key_enabled(true);
    t.key(Key::Space);
    TB_COMPARE(t.completed.count(), 1u);
}
TB_TEST(tableKeepsSelectionAndCanHideMetadata) {
    Tree t;
    t.view.set_current_task_id("parent");
    t.view.set_layout("table", {4, 5});
    TB_COMPARE(t.view.layout(), "table");
    TB_COMPARE(t.view.current_task_id(), "parent");
    TB_COMPARE(t.view.hidden_columns(), (std::vector<int>{4, 5}));
    TB_VERIFY(t.view.column_width(0) >= 280);
    t.view.set_layout("list");
    TB_COMPARE(t.view.layout(), "list");
    TB_COMPARE(t.view.current_task_id(), "parent");
    TB_COMPARE(t.view.max_scroll_x(), 0.f);
}
TB_TEST(narrowListStretchesTitleAndKeepsActionsSeparate) {
    Tree t(300, 180);
    TB_COMPARE(t.view.row_bounds(0).width, 300.f);
    TB_VERIFY(t.view.row_bounds(0).height > 34);
    t.click(t.view.completion_rect(0), 2);
    t.click(t.view.menu_rect(0), 2);
    TB_VERIFY(t.details.empty());
    t.view.set_layout("table");
    t.click(t.view.completion_rect(0));
    TB_COMPARE(t.completed.count(), 1u);
    t.view.set_column_width(0, 100);
    TB_COMPARE(t.view.column_width(0), 280.f);
}
TB_TEST(selectionRefreshUsesFreshActionIndex) {
    Tree t;
    bool refreshed = false;
    auto slot = t.view.selectionChanged.connect([&] {
        if (std::exchange(refreshed, true))
            return;
        t.reload();
    });
    t.click(t.view.completion_rect(0));
    TB_VERIFY(refreshed);
    TB_COMPARE(t.completed.count(), 1u);
    TB_COMPARE(std::get<0>(t.completed.at(0)), "parent");
}
TB_TEST(cancelledSelectionDoesNotInvokeActions) {
    Tree t;
    t.view.set_current_task_id("parent");
    auto slot = t.view.selectionChanged.connect([&] {
        if (t.view.current_task_id() != "parent")
            t.view.set_current_task_id("parent");
    });
    for (auto layout : {"list", "table"}) {
        t.view.set_layout(layout);
        TB_VERIFY(t.host.settle());
        t.click(t.view.completion_rect(1));
        t.click(t.view.menu_rect(1));
        t.click(t.view.row_bounds(1).intersected(t.view.bounds), 2);
    }
    TB_COMPARE(t.view.current_task_id(), "parent");
    TB_VERIFY(t.completed.empty());
    TB_VERIFY(t.menus.empty());
    TB_VERIFY(t.details.empty());
}
TB_TEST(dragHandlerIsPreservedInBothLayouts) {
    Tree t;
    tb::test::SignalRecorder<std::string, std::string> drops;
    t.view.drop_handler = [&](const auto& from, const auto& to, DropPosition pos) {
        drops.record(from, to);
        return pos == DropPosition::BelowItem;
    };
    for (auto layout : {"list", "table"}) {
        t.view.set_layout(layout, {4});
        auto& rows = t.view.visible_rows();
        TB_VERIFY(t.view.drop_handler(rows.at(0).task_id, rows.at(1).task_id, DropPosition::BelowItem));
    }
    TB_COMPARE(drops.count(), 2u);
    TB_COMPARE(std::get<0>(drops.at(1)), "parent");
    TB_COMPARE(std::get<1>(drops.at(1)), "child");
}
static void resize_and_reveal(Tree& t, int width) {
    t.host.call("view.configure", {{"width", width}, {"height", 240}});
    TB_VERIFY(t.host.settle());
    TB_COMPARE(t.view.bounds.width, static_cast<float>(width));
    t.view.scroll_to(0, t.view.max_scroll_y());
    TB_VERIFY(t.host.settle());
    t.view.scroll_to(0, t.view.max_scroll_y());
    TB_COMPARE(t.view.visible_row_range().second, 9u);
    TB_VERIFY(!t.view.row_bounds(8).intersected(t.view.bounds).empty());
}
TB_TEST(denseDeepTreeStaysReachableAcrossLayoutsAndResizes) {
    auto dense = dense_tree();
    Tree t(360, 240);
    std::unordered_map<std::string, std::vector<const TaskRecord*>> children;
    for (size_t i = 1; i < dense.branch.size(); ++i)
        children[dense.branch[i].parent_id].push_back(&dense.branch[i]);
    t.view.set_tree({&dense.branch.front()}, children, {}, dense.snapshot);
    TB_VERIFY(t.host.settle());
    auto rows = t.view.visible_rows();
    TB_VERIFY(rows.front().metadata_line.starts_with("Subtasks: 0/1"));
    TB_VERIFY(rows.front().metadata_line.find("#tag39") != std::string::npos);
    TB_VERIFY(t.view.row_bounds(0).height > 40);
    auto width = t.view.row_bounds(0).width;
    TB_COMPARE(width, 360.f);
    rows.front().metadata_line.clear();
    t.view.set_rows(rows);
    TB_COMPARE(t.view.row_bounds(0).width, width);
    t.view.set_tree({&dense.branch.front()}, children, {}, dense.snapshot);
    for (std::string layout : {"list", "table"}) {
        t.view.set_layout(layout, {4, 5});
        t.view.expand_all();
        if (layout == "table")
            TB_VERIFY(t.view.column_width(0) >= 280);
        TB_COMPARE(t.view.visible_rows().at(8).depth, 8);
        TB_COMPARE(t.view.visible_rows().at(8).task_id, "deep-8");
        resize_and_reveal(t, 520);
        resize_and_reveal(t, 360);
        screenshot(t.host, "deep-" + layout + ".png");
        t.actions();
    }
    TB_COMPARE(t.completed.count(), 2u);
    TB_COMPARE(t.menus.count(), 2u);
}
TB_TEST(taskMenusKeepSelection) {
    for (auto layout : {"list", "table"})
        for (bool keyboard : {true, false}) {
            Tree t(480);
            t.view.set_layout(layout);
            t.view.set_current_task_id("parent");
            t.view.select_all();
            if (keyboard)
                t.key(Key::F10, ModShift);
            else
                t.click(t.view.menu_rect(1));
            TB_COMPARE(t.menus.count(), 1u);
            TB_COMPARE(std::get<0>(t.menus.at(0)), keyboard ? "parent" : "child");
            TB_COMPARE(t.view.selected_task_ids().size(), 2u);
        }
}
TB_TEST(cachedProgressCountsHiddenChildrenAndRefreshes) {
    Tree t;
    auto& grandchild = t.snapshot.tasks["grandchild"];
    grandchild.id = "grandchild";
    grandchild.parent_id = "child";
    grandchild.status = TaskStatus::Done;
    auto progress = count_task_progress(t.snapshot);
    TB_COMPARE(progress.at("child").completed, 1);
    auto refresh = [&] {
        t.view.set_tree({&t.snapshot.tasks.at("parent"), &grandchild}, {}, {}, t.snapshot, {}, &progress);
        return t.view.visible_rows().front().progress;
    };
    auto first = refresh();
    TB_COMPARE(first.completed, 1);
    TB_COMPARE(first.total, 1);
    t.snapshot.tasks.at("child").status = TaskStatus::Waiting;
    progress = count_task_progress(t.snapshot);
    auto next = refresh();
    TB_COMPARE(next.completed, 0);
    TB_COMPARE(next.total, 1);
    TB_COMPARE(t.view.visible_rows().at(1).progress.total, 0);
    TB_COMPARE(t.view.visible_rows().at(1).progress.completed, 0);
}
static void populate(Tree& t) {
    std::vector<TaskRowModel> rows(1500);
    for (size_t i = 0; i < rows.size(); ++i) {
        rows[i].task_id = std::to_string(i);
        rows[i].title = std::string(i % 3 == 0 ? 150 : 12, 'w');
    }
    t.view.set_rows(std::move(rows));
    TB_VERIFY(t.host.settle());
}
TB_TEST(fenwickVirtualization) {
    Tree t;
    populate(t);
    for (auto layout : {"list", "table"}) {
        t.view.set_layout(layout);
        t.view.scroll_to(0, t.view.row_bounds(750).y + t.view.scroll_y() -
                                (t.view.layout() == "table" ? 32.f : 0.f));
        TB_VERIFY(t.host.settle());
        auto [first, last] = t.view.visible_row_range();
        TB_VERIFY(first <= 750 && last > 750 && last - first < 15);
        TB_COMPARE(t.view.row_bounds(750).bottom(), t.view.row_bounds(751).y);
        t.view.scroll_to(0, t.view.max_scroll_y());
        TB_COMPARE(t.view.visible_row_range().second, 1500u);
    }
}
TB_TEST(scrollbarDragAndNamedColors) {
    Tree t;
    Settings settings;
    settings.tag_colors["release"] = "CornflowerBlue";
    t.reload(settings);
    TB_COMPARE(t.view.visible_rows().front().tag_background.value(), (nuski::Color{100, 149, 237, 255}));
    populate(t);
    auto& ctx = t.host.context();
    TB_VERIFY(t.view.onPointer({436, 8, MouseButton::Left, true}, ctx));
    TB_VERIFY(t.view.onMove({436, 190}, ctx));
    TB_VERIFY(t.view.scroll_y() > t.view.max_scroll_y() / 2);
    TB_VERIFY(t.view.onPointer({436, 190, MouseButton::Left, false}, ctx));
    auto y = t.view.scroll_y();
    t.view.onMove({436, 20}, ctx);
    TB_COMPARE(t.view.scroll_y(), y);
}
TB_TEST_MAIN()
