// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/model.h"
#include "storage/settings_codec.h"

#include <nuski/core/signal.h>
#include <nuski/core/theme.h>
#include <nuski/gfx/types.h>
#include <nuski/ui/ui_context.h>
#include <nuski/ui/widget.h>

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace todobench {

struct TaskProgress {
    int completed{0};
    int total{0};
};

using TaskProgressMap = std::unordered_map<std::string, TaskProgress>;

TaskProgressMap count_task_progress(const WorkspaceSnapshot& snapshot);
std::string status_label(TaskStatus status);
std::string priority_label(Priority priority);
nuski::Color status_color(TaskStatus status);

struct TaskRowModel {
    std::string task_id;
    std::string parent_id;
    std::string title;
    TaskStatus status{TaskStatus::Todo};
    Priority priority{Priority::Normal};
    std::string due_iso;
    std::vector<std::string> tags;
    std::string tags_text;
    std::string project_id;
    std::string project_name;
    std::string metadata_line;
    TaskProgress progress;
    int depth{0};
    bool has_children{false};
    bool expanded{true};
    bool completed{false};
    std::optional<nuski::Color> foreground;
    std::optional<nuski::Color> background;
    std::optional<nuski::Color> tag_background;
    std::optional<nuski::Color> tag_foreground;
    bool bold{false};
    bool italic{false};
    bool strikethrough{false};
    std::string project_icon_path;
    std::string tooltip;
    std::string accessible_name;
    std::string accessible_description;
};

TaskRowModel make_task_row(const TaskRecord& task, const Settings& settings,
                           const WorkspaceSnapshot& snapshot,
                           const std::string& project_context = {},
                           const TaskProgressMap* progress = nullptr,
                           int depth = 0, bool has_children = false,
                           bool expanded = true);

std::vector<TaskRowModel> flatten_task_tree(
    const std::vector<const TaskRecord*>& roots,
    const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children,
    const Settings& settings, const WorkspaceSnapshot& snapshot,
    const std::string& project_context, const TaskProgressMap& progress,
    const std::unordered_set<std::string>& collapsed_ids);

enum class DropPosition { OnItem, AboveItem, BelowItem };

class TaskTreeView final : public nuski::ui::Widget {
public:
    static constexpr int kColumnCount = 6;
    static constexpr int kTitleColumn = 0;
    static constexpr int kStatusColumn = 1;
    static constexpr int kPriorityColumn = 2;
    static constexpr int kDueColumn = 3;
    static constexpr int kTagsColumn = 4;
    static constexpr int kProjectColumn = 5;
    static constexpr float kMinTitleColumnWidth = 280.f;
    static constexpr float kTableHeaderHeight = 32.f;
    static constexpr float kTableRowHeight = 32.f;
    static constexpr std::size_t kNone = std::string::npos;

    using DropHandler = std::function<bool(const std::string& source_id,
                                           const std::string& target_id,
                                           DropPosition position)>;

    TaskTreeView();

    DropHandler drop_handler;

    void set_tree(const std::vector<const TaskRecord*>& roots,
                  const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children,
                  const Settings& settings, const WorkspaceSnapshot& snapshot,
                  const std::string& project_context = {},
                  const TaskProgressMap* progress = nullptr);
    void set_rows(std::vector<TaskRowModel> rows);
    [[nodiscard]] const std::vector<TaskRowModel>& visible_rows() const noexcept;

    void set_layout(std::string_view layout, const std::vector<int>& hidden_columns = {});
    [[nodiscard]] std::string layout() const;
    [[nodiscard]] const std::vector<int>& hidden_columns() const noexcept;

    void set_completion_key_enabled(bool enabled);
    void set_drag_enabled(bool enabled);

    bool set_expanded(std::string_view task_id, bool expanded);
    [[nodiscard]] bool is_expanded(std::string_view task_id) const;
    void expand_all();
    void collapse_all();

    [[nodiscard]] std::string current_task_id() const;
    [[nodiscard]] std::vector<std::string> selected_task_ids() const;
    void set_current_task_id(std::string_view task_id);
    void set_selected_task_ids(const std::vector<std::string>& ids);
    void select_all();
    void clear_selection();

    [[nodiscard]] float column_width(int column) const;
    void set_column_width(int column, float width);

    [[nodiscard]] float scroll_x() const noexcept;
    [[nodiscard]] float scroll_y() const noexcept;
    [[nodiscard]] float max_scroll_x() const noexcept;
    [[nodiscard]] float max_scroll_y() const noexcept;
    void scroll_to(float x, float y);
    [[nodiscard]] std::pair<std::size_t, std::size_t> visible_row_range() const noexcept;
    [[nodiscard]] nuski::gfx::RectF row_bounds(std::size_t idx) const noexcept;
    [[nodiscard]] nuski::gfx::RectF chevron_rect(std::size_t idx) const noexcept;
    [[nodiscard]] nuski::gfx::RectF completion_rect(std::size_t idx) const noexcept;
    [[nodiscard]] nuski::gfx::RectF menu_rect(std::size_t idx) const noexcept;

    nuski::Signal<std::string> completionRequested;
    nuski::Signal<std::string, nuski::gfx::RectF> menuRequested;
    nuski::Signal<std::string> detailsRequested;
    nuski::Signal<> selectionChanged;
    nuski::Signal<std::string, bool> expansionChanged;

    nuski::gfx::SizeF measure(float availW, float availH) override;
    void arrange(nuski::gfx::RectF box) override;
    nuski::window::CursorShape cursorShape() const override;
    void paint(nuski::gfx::Painter& p, nuski::ui::UiContext& c) override;
    bool onPointer(const nuski::window::PointerButtonEvent& e, nuski::ui::UiContext& c) override;
    bool onMove(const nuski::window::PointerMoveEvent& e, nuski::ui::UiContext& c) override;
    bool onScroll(const nuski::window::ScrollEvent& e, nuski::ui::UiContext& c) override;
    bool canConsumeScroll(float dx, float dy) const override;
    bool onKey(const nuski::window::KeyEvent& e, nuski::ui::UiContext& c) override;
    void onCancel() override;

private:
    enum class ScrollAxis { None, Vertical, Horizontal };
    struct Scrollbar {
        nuski::gfx::RectF track;
        nuski::gfx::RectF thumb;
    };

    struct CachedIcon {
        bool attempted{false};
        bool loaded{false};
        std::string sprite_key;
        nuski::gfx::Image image;
    };

    [[nodiscard]] bool is_table() const noexcept;
    [[nodiscard]] float header_height() const noexcept;
    [[nodiscard]] nuski::gfx::RectF body_rect() const noexcept;
    [[nodiscard]] bool is_column_hidden(int col) const noexcept;
    [[nodiscard]] float total_columns_width() const noexcept;
    [[nodiscard]] float total_content_height() const noexcept;
    [[nodiscard]] float list_layout_width() const noexcept;
    [[nodiscard]] nuski::gfx::RectF title_cell_rect(std::size_t idx) const noexcept;
    [[nodiscard]] nuski::gfx::RectF header_cell_rect(std::size_t vis_idx) const noexcept;
    [[nodiscard]] nuski::gfx::RectF resize_handle_rect(std::size_t vis_idx) const noexcept;
    [[nodiscard]] std::size_t row_at(float x, float y) const noexcept;
    [[nodiscard]] int resize_handle_at(float x, float y) const noexcept;
    [[nodiscard]] std::size_t find_visible_index(std::string_view task_id) const noexcept;
    [[nodiscard]] std::size_t find_visible_parent(std::size_t idx) const noexcept;
    [[nodiscard]] std::size_t page_row_count() const noexcept;
    [[nodiscard]] Scrollbar scrollbar(ScrollAxis axis) const noexcept;
    [[nodiscard]] ScrollAxis scrollbar_at(float x, float y) const noexcept;
    void begin_scroll(ScrollAxis axis, float x, float y);
    void drag_scrollbar(float x, float y);

    void rebuild_column_offsets();
    void rebuild_parent_map();
    void rebuild_visible_rows();
    void rebuild_row_offsets();
    [[nodiscard]] float row_top(std::size_t idx) const noexcept;
    [[nodiscard]] std::size_t row_index_at_offset(float y) const noexcept;
    void update_row_height(std::size_t idx, float height);
    void measure_visible_list_rows(nuski::ui::UiContext& c);
    void clamp_scroll();
    void reveal_row(std::size_t idx);
    void sync_widget_metadata();
    bool prune_selection_to_visible();
    void notify_selection_changed();

    bool select_single_index(std::size_t idx);
    bool toggle_index_selection(std::size_t idx);
    bool select_range_to_index(std::size_t idx);
    bool ensure_row_selected_for_action(std::size_t idx);

    [[nodiscard]] bool is_valid_drop(std::string_view source_id,
                                     std::string_view target_id) const;
    void update_drag_target(float x, float y);
    void finish_drag(float x, float y);
    void clear_drag_state();

    bool handle_left_press(const nuski::window::PointerButtonEvent& e);
    bool handle_right_press(const nuski::window::PointerButtonEvent& e);
    bool update_hover(float x, float y);
    bool handle_row_control_click(const nuski::window::PointerButtonEvent& e, std::size_t idx);
    bool handle_row_body_click(const nuski::window::PointerButtonEvent& e, std::size_t idx);
    bool handle_vertical_key(const nuski::window::KeyEvent& e, std::size_t cur);
    bool handle_horizontal_key(nuski::window::Key key, std::size_t cur);

    std::optional<nuski::gfx::AtlasRegion> resolve_project_icon(nuski::ui::UiContext& c,
                                                                const std::string& path);
    void paint_indent_guides(nuski::gfx::Painter& p, nuski::ui::UiContext& c,
                             int depth, nuski::gfx::RectF cell) const;
    void paint_row_controls(nuski::gfx::Painter& p, nuski::ui::UiContext& c,
                            std::size_t idx, nuski::gfx::RectF cell,
                            nuski::Color fg, bool selected);
    void paint_list_row(nuski::gfx::Painter& p, nuski::ui::UiContext& c, std::size_t idx);
    void paint_table_cell(nuski::gfx::Painter& p, nuski::ui::UiContext& c,
                          std::size_t idx, int col, nuski::gfx::RectF cell,
                          nuski::Color fg, bool selected);
    void paint_table_row(nuski::gfx::Painter& p, nuski::ui::UiContext& c, std::size_t idx);
    void paint_body(nuski::gfx::Painter& p, nuski::ui::UiContext& c);
    void paint_header(nuski::gfx::Painter& p, nuski::ui::UiContext& c);
    void paint_drop_indicator(nuski::gfx::Painter& p, nuski::ui::UiContext& c) const;
    void paint_scrollbars(nuski::gfx::Painter& p, nuski::ui::UiContext& c) const;

    std::string layout_{"list"};
    std::vector<int> hidden_columns_;
    std::array<float, kColumnCount> column_widths_{340.f, 110.f, 96.f, 112.f, 160.f, 140.f};
    std::vector<int> visible_columns_{0};
    std::vector<float> col_offsets_{0.f, 340.f};

    std::vector<TaskRowModel> all_rows_;
    std::vector<TaskRowModel> visible_rows_;
    std::unordered_map<std::string, std::size_t> id_to_visible_index_;
    std::unordered_map<std::string, std::string> parent_by_id_;
    std::unordered_set<std::string> collapsed_ids_;
    std::vector<float> row_heights_;
    std::vector<float> height_sums_{0.f};  // One-based Fenwick tree for list rows.
    std::vector<std::uint8_t> row_measured_;

    std::string current_task_id_;
    std::string anchor_task_id_;
    std::unordered_set<std::string> selected_ids_;

    bool completion_key_enabled_{true};
    bool drag_enabled_{true};

    float scroll_x_{0.f};
    float scroll_y_{0.f};
    ScrollAxis scroll_drag_{ScrollAxis::None};
    float thumb_grab_offset_{0.f};

    std::size_t hovered_row_{kNone};
    std::size_t hovered_menu_row_{kNone};
    std::size_t hovered_check_row_{kNone};
    int resizing_col_{-1};
    int hover_resize_col_{-1};
    float resize_start_x_{0.f};
    float resize_start_width_{0.f};

    std::string press_task_id_;
    float press_x_{0.f};
    float press_y_{0.f};
    bool dragging_{false};
    std::string drop_target_id_;
    DropPosition drop_position_{DropPosition::OnItem};
    bool drop_valid_{false};

    nuski::ui::IconMask chevron_right_mask_;
    nuski::ui::IconMask chevron_down_mask_;
    nuski::ui::IconMask check_mask_;
    std::unordered_map<std::string, CachedIcon> icon_cache_;
};

}  // namespace todobench
