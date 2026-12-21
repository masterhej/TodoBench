// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/markdown_commands.h"
#include "storage/history_store.h"

#include <nuski/core/thread_pool.h>
#include <nuski/gfx/image.h>
#include <nuski/ui/layout.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nuski::ui {
class Button;
class Label;
class LineEdit;
class TabBar;
class ToolButton;
}  // namespace nuski::ui

namespace todobench {

class MarkdownHistoryView;
class MarkdownVisualView;

class MarkdownEditor final : public nuski::ui::FlexBox {
public:
    explicit MarkdownEditor();
    ~MarkdownEditor() override;

    void set_markdown(const std::string& markdown);
    std::string markdown() const;
    bool is_dirty() const;
    void mark_clean();
    bool visual_supported() const noexcept { return visual_supported_; }
    void set_editable(bool editable);
    void set_task_directory(const std::filesystem::path& directory);
    void set_image_importer(std::function<std::string(const nuski::gfx::Image&)> importer);
    void set_link_interceptor(std::function<bool(const std::string&)> interceptor);
    void set_overlays(nuski::ui::OverlayStack* overlays);
    void set_history(const std::vector<HistoryEntry>& entries);
    bool has_note_focus() const;
    void find_in_notes();
    void set_active_tab(int index);
    int active_tab() const;
    bool paste_image(const nuski::gfx::Image& image);

    void insert_bold();
    void insert_italic();
    void insert_strikethrough();
    void insert_heading(int level);
    void insert_bullets();
    void insert_numbered();
    void insert_checklist();
    void insert_quote();
    void insert_code();
    void insert_link();
    void insert_image();
    void insert_table();

    nuski::Signal<> edited;
    nuski::Signal<std::string> linkActivated;

private:
    class SourceTextEdit;

    void build_toolbar();
    void build_find_bar();
    void build_tabs_and_views();
    void wire_signals();
    void add_toolbar_button(std::string label, std::string tooltip, std::string_view icon,
                            std::function<void()> callback);
    void add_toolbar_separator();

    bool can_format() const noexcept;
    void apply_editable_state();
    void revalidate_visual();
    void sync_views_from_canonical(bool updateSource, bool updateVisual, bool updateHistory);
    void on_tab_changed(int index);
    void on_source_changed(const std::string& text);
    void on_visual_source_changed(const std::string& text);

    void apply_command(const std::function<MarkdownEdit(std::string_view, std::size_t, std::size_t)>& fn);
    void apply_markdown_edit(const MarkdownEdit& edit, bool pushUndo, bool reopenVisual);
    void flush_checkbox_edits();
    bool perform_undo();
    bool perform_redo();

    nuski::ui::OverlayStack* resolve_overlays();
    void open_link_dialog(std::size_t selStart, std::size_t selEnd, bool reopenVisual);
    void import_image_from_paths(const std::vector<std::string>& paths);

    void apply_find_query(const std::string& query, bool selectMatch = false);
    void find_step(bool forward);
    void close_find_bar();
    void update_find_status();
    void rebuild_source_find_matches();
    void select_source_match();

    nuski::ui::FlexBox* toolbar_{nullptr};
    std::vector<nuski::ui::ToolButton*> toolbar_buttons_;
    nuski::ui::TabBar* tabs_{nullptr};
    nuski::ui::FlexBox* find_bar_{nullptr};
    nuski::ui::LineEdit* find_input_{nullptr};
    nuski::ui::Label* find_status_{nullptr};
    nuski::ui::Button* find_prev_btn_{nullptr};
    nuski::ui::Button* find_next_btn_{nullptr};
    nuski::ui::Button* find_close_btn_{nullptr};
    nuski::ui::StackBox* stack_{nullptr};
    MarkdownVisualView* visual_{nullptr};
    SourceTextEdit* source_{nullptr};
    MarkdownHistoryView* history_{nullptr};

    std::string original_markdown_;
    std::string canonical_markdown_;
    std::uint64_t document_generation_{0};
    struct CheckboxEdit {
        std::size_t byte;
        char before, after;
    };
    static constexpr std::size_t undo_depth = 256;
    MarkdownUndoStack undo_stack_{{}, undo_depth};
    std::deque<CheckboxEdit> checkbox_edits_;
    std::filesystem::path task_directory_;
    std::function<std::string(const nuski::gfx::Image&)> image_importer_;
    nuski::WeakRef<nuski::ui::OverlayStack> overlays_;
    std::unique_ptr<nuski::ThreadPool> dialog_pool_;
    std::optional<nuski::Future<bool>> pending_dialog_;

    std::vector<std::size_t> source_find_matches_;
    std::size_t source_find_index_{0};
    bool edited_since_load_{false};
    bool updating_{false};
    bool visual_supported_{true};
    bool editable_{true};
    int active_tab_{0};
};

}  // namespace todobench
