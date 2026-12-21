// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/markdown_doc_model.h"
#include "domain/markdown_commands.h"

#include <nuski/gfx/image.h>
#include <nuski/ui/widget.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace todobench {

// Nuski normalizes line endings in both the source and inline text controls.
namespace markdown_text {
std::size_t source_offset(std::string_view source, std::size_t editorOffset);
std::size_t editor_offset(std::string_view source, std::size_t sourceOffset);
std::string restore_endings(std::string_view text, std::string_view previous,
                            std::string_view document);
}  // namespace markdown_text

class MarkdownVisualView final : public nuski::ui::Widget {
public:
    explicit MarkdownVisualView();

    void set_markdown(const std::string& markdown);
    const std::string& markdown() const noexcept { return model_.source; }
    std::string effective_markdown() const;

    void set_editable(bool editable);
    bool editable() const noexcept { return editable_; }

    void set_visual_supported(bool supported, std::string message = {});
    bool visual_supported() const noexcept { return visual_supported_; }
    const std::string& validation_message() const noexcept { return validation_message_; }

    void set_task_directory(const std::filesystem::path& directory);

    void set_find_query(std::string query, bool reveal = true);
    const std::string& find_query() const noexcept { return find_query_; }
    std::size_t find_match_count() const noexcept { return find_matches_.size(); }
    bool find_next();
    bool find_prev();

    bool toggle_checkbox_at_byte(std::size_t checkbox_byte);
    void commit_active_edit();
    void cancel_active_edit();
    bool has_active_edit() const noexcept { return editing_active_; }
    bool has_edit_selection() const noexcept { return editing_active_ || has_last_selection_; }
    std::optional<std::size_t> changed_checkbox() const noexcept { return changed_checkbox_; }
    bool has_focus_within(const nuski::ui::UiContext* ctx) const noexcept;
    std::pair<std::size_t, std::size_t> canonical_selection() const;
    void focus_block_for_offset(std::size_t byte_offset, std::size_t sel_start, std::size_t sel_end);

    void set_paste_image_handler(std::function<bool(const nuski::gfx::Image&)> handler);
    void set_link_interceptor(std::function<bool(const std::string&)> interceptor);
    void set_undo_redo_handlers(std::function<bool()> on_undo, std::function<bool()> on_redo);

    nuski::Signal<const std::string&> sourceChanged;
    nuski::Signal<std::string> linkActivated;

    nuski::ui::SizeF measure(float availW, float availH) override;
    void arrange(nuski::ui::RectF box) override;
    nuski::ui::Widget* hitTest(float x, float y) override;
    nuski::window::CursorShape cursorShape() const override;
    void paint(nuski::ui::Painter& p, nuski::ui::UiContext& c) override;
    bool onPointer(const nuski::ui::PointerButtonEvent& e, nuski::ui::UiContext& c) override;
    bool onMove(const nuski::ui::PointerMoveEvent& e, nuski::ui::UiContext& c) override;
    void onCancel() override;
    bool onScroll(const nuski::ui::ScrollEvent& e, nuski::ui::UiContext& c) override;
    bool canConsumeScroll(float dx, float dy) const override;
    bool onKey(const nuski::ui::KeyEvent& e, nuski::ui::UiContext& c) override;

protected:
    void paintChildren(nuski::ui::Painter& p, nuski::ui::UiContext& c) override;
    void paintForeground(nuski::ui::Painter& p, nuski::ui::UiContext& c) override;

private:
    class InlineBlockEditor;

    struct LaidOutToken {
        nuski::ui::RectF rect{};
        std::string text;
        MdStyle style{MdStyle::None};
        float fontSize{14.f};
        bool bold{false};
        bool italic{false};
        bool monospace{false};
        std::string url;
        std::string alt;
    };

    struct LinkHit {
        nuski::ui::RectF rect{};
        std::string url;
    };

    struct CheckboxHit {
        nuski::ui::RectF rect{};
        std::size_t checkboxByte{std::string::npos};
        bool checked{false};
    };

    struct TableCellLayout {
        nuski::ui::RectF rect{};
        std::vector<LaidOutToken> tokens;
    };

    struct TableRowLayout {
        bool isHeader{false};
        nuski::ui::RectF rect{};
        std::vector<TableCellLayout> cells;
    };

    struct ImagePlacement {
        nuski::ui::RectF rect{};
        std::string target;
        std::string alt;
    };

    struct BlockLayout {
        std::size_t blockIndex{};
        MdBlockKind kind{MdBlockKind::Paragraph};
        nuski::ui::RectF rect{};
        std::vector<LaidOutToken> tokens;
        std::vector<std::string> codeLines;
        std::vector<TableRowLayout> tableRows;
        std::optional<CheckboxHit> checkbox;
        std::optional<ImagePlacement> image;
        std::string prefixLabel;
        nuski::ui::RectF prefixRect{};
        int headingLevel{0};
    };

    struct FindMatch {
        std::size_t blockLayoutIndex{};
        float contentY{};
        float contentHeight{};
    };

    struct CachedImage {
        bool attempted{false};
        std::string cacheKey;
        std::optional<nuski::gfx::Image> image;
    };

    nuski::ui::RectF viewport_rect() const noexcept;
    nuski::ui::RectF scrollbar_handle() const noexcept;
    float max_scroll() const noexcept;
    void clamp_scroll() noexcept;
    void scroll_into_view(float contentY, float height) noexcept;

    void invalidate_layout() noexcept;
    void load_source(std::string markdown);
    MarkdownEdit draft_edit() const;
    void ensure_layout(nuski::ui::UiContext* ctx);
    void rebuild_layout(float contentWidth, nuski::ui::UiContext* ctx);
    void layout_block(std::size_t idx, float contentWidth, float& y, nuski::ui::UiContext* ctx);
    void layout_runs(const std::vector<MdInlineRun>& runs, float startX, float maxWidth, float fontSize,
                     bool heading, bool preserveNewlines, float& y, std::vector<LaidOutToken>& out,
                     nuski::ui::UiContext* ctx);
    void layout_image_run(const MdInlineRun& run, float startX, float maxWidth, float maxRight,
                          float fontSize, float lineH, float& x, float& y, float& rowH,
                          std::vector<LaidOutToken>& out);
    void layout_text_run(const MdInlineRun& run, float startX, float maxRight, float fontSize,
                         float lineH, bool heading, bool preserveNewlines, float& x, float& y,
                         float& rowH, std::vector<LaidOutToken>& out, nuski::ui::UiContext* ctx);
    void layout_code_fence(const MdBlock& block, BlockLayout& layout, float contentWidth, float& y);
    void layout_table(const MdBlock& block, BlockLayout& layout, float contentWidth, float& y,
                      nuski::ui::UiContext* ctx);
    TableRowLayout layout_table_row(const std::vector<MdTableCell>& cells, std::size_t cols,
                                    float colW, bool isHeader, float& y, nuski::ui::UiContext* ctx);
    void layout_image_block(const MdBlock& block, BlockLayout& layout, float contentWidth, float& y);
    void rebuild_find_matches();

    const CheckboxHit* find_checkbox_at(float cx, float cy) const noexcept;
    const LinkHit* find_link_at(float cx, float cy) const noexcept;
    std::optional<std::size_t> find_block_at(float cx, float cy) const noexcept;
    bool handle_shortcut_key(const nuski::window::KeyEvent& e, nuski::ui::UiContext& c);
    bool handle_scroll_key(const nuski::window::KeyEvent& e);

    const CachedImage& resolve_local_image(const std::string& target);
    void paint_banner(nuski::ui::Painter& p, nuski::ui::UiContext& c) const;
    void paint_block(nuski::ui::Painter& p, nuski::ui::UiContext& c, const BlockLayout& layout);
    void paint_tokens(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                      const std::vector<LaidOutToken>& tokens, float offsetY);
    void paint_token(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                     const LaidOutToken& tok, nuski::ui::RectF screenRect);
    void paint_code_fence(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                          const BlockLayout& layout, float offsetY);
    void paint_table(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                     const BlockLayout& layout, float offsetY);
    void paint_image_rect(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                          const std::string& target, const std::string& alt,
                          nuski::ui::RectF screenRect);
    void paint_checkbox(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                        const CheckboxHit& hit, float offsetY) const;
    void paint_find_match_in_text(nuski::ui::Painter& p, nuski::ui::UiContext& c,
                                  const std::string& text, nuski::ui::RectF rect,
                                  float fontSize, bool bold, bool italic, bool monospace) const;

    void begin_edit_block(std::size_t blockIndex, nuski::ui::UiContext* ctx,
                          std::optional<std::pair<std::size_t, std::size_t>> relSel = std::nullopt);
    void begin_append_edit(nuski::ui::UiContext* ctx);
    void position_inline_editor();
    void update_hover_targets(float x, float y);
    bool handle_pointer_click(const nuski::ui::PointerButtonEvent& e, nuski::ui::UiContext& c);
    void activate_link(const std::string& url);

    MarkdownDocModel model_;
    std::unordered_map<std::size_t, std::size_t> checkbox_blocks_;
    std::optional<std::size_t> changed_checkbox_;
    std::filesystem::path task_directory_;
    bool editable_{true};
    bool visual_supported_{true};
    std::string validation_message_;

    std::string find_query_;
    std::vector<FindMatch> find_matches_;
    std::size_t active_find_index_{0};

    std::vector<BlockLayout> layouts_;
    std::vector<LinkHit> link_hits_;
    float content_height_{0.f};
    float banner_height_{0.f};
    float scroll_y_{0.f};
    bool layout_dirty_{true};
    float last_layout_width_{-1.f};
    float last_layout_scale_{-1.f};
    std::uint64_t last_font_rev_{0};
    std::uint64_t last_mono_font_rev_{0};

    bool scrollbar_dragging_{false};
    float scrollbar_grab_y_{0.f};
    std::string hovered_link_;
    bool hovering_checkbox_{false};
    bool hovering_editable_block_{false};

    InlineBlockEditor* inline_editor_{nullptr};
    bool editing_active_{false};
    bool editing_append_{false};
    bool committing_edit_{false};
    std::size_t editing_block_index_{std::string::npos};
    std::size_t edit_src_start_{0};
    std::size_t edit_src_end_{0};
    std::size_t last_sel_start_{0};
    std::size_t last_sel_end_{0};
    bool has_last_selection_{false};

    std::unordered_map<std::string, CachedImage> image_cache_;
    std::function<bool(const nuski::gfx::Image&)> paste_image_handler_;
    std::function<bool(const std::string&)> link_interceptor_;
    std::function<bool()> undo_handler_;
    std::function<bool()> redo_handler_;
};

}  // namespace todobench
