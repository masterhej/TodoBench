// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/markdown_history_view.h"

#include <nuski/gfx/text_layout.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/ui_context.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>
#include <utility>

namespace todobench {
namespace {

using nuski::Color;
using nuski::gfx::TextLayout;
using nuski::gfx::TextShapeParams;
using nuski::ui::Button;
using nuski::ui::ButtonVariant;
using nuski::ui::Direction;
using nuski::ui::FlexBox;
using nuski::ui::Label;
using nuski::ui::Painter;
using nuski::ui::RectF;
using nuski::ui::SemanticRole;
using nuski::ui::SizeF;
using nuski::ui::UiContext;
using nuski::ui::Widget;
using nuski::window::CursorShape;
using nuski::window::Key;
using nuski::window::KeyEvent;
using nuski::window::MouseButton;
using nuski::window::PointerButtonEvent;
using nuski::window::PointerMoveEvent;
using nuski::window::ScrollEvent;

constexpr float kListRowHeight = 30.f;
constexpr float kDiffRowHeight = 20.f;
constexpr float kDiffFontSize = 13.f;
constexpr float kScrollbarWidth = 10.f;
constexpr float kGutterWidthDiff = 84.f;
constexpr float kGutterWidthPlain = 46.f;

Color with_alpha(Color c, std::uint8_t alpha) noexcept {
    return {c.r, c.g, c.b, alpha};
}

std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv) out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

std::string format_line_num(std::size_t n) {
    return n == 0 ? "" : std::to_string(n);
}

std::vector<DiffLine> snapshot_lines(std::string_view markdown) {
    std::vector<DiffLine> rows;
    std::size_t lineNo = 1;
    std::size_t pos = 0;
    while (pos < markdown.size()) {
        const auto end = markdown.find_first_of("\r\n", pos);
        const auto slice = end == std::string_view::npos ? markdown.substr(pos)
                                                         : markdown.substr(pos, end - pos);
        rows.push_back({DiffKind::Equal, std::string(slice), lineNo, lineNo});
        ++lineNo;
        if (end == std::string_view::npos) break;
        const bool crlf = markdown[end] == '\r' && end + 1 < markdown.size() && markdown[end + 1] == '\n';
        pos = end + (crlf ? 2 : 1);
    }
    return rows;
}

void draw_mono_text(Painter& p, UiContext& c, RectF box, std::string_view text, Color color,
                    float fontSize) {
    if (text.empty() || box.empty()) return;
    const auto& fonts = c.fontCollection(true);
    TextShapeParams params;
    params.direction = nuski::gfx::BidiDirection::Auto;
    const auto run = TextLayout::shape(text, fonts, fontSize, params, c.scale, 400u, false);
    const auto m = fonts.primary().metrics();
    const float px = fontSize * c.scale;
    const float ascentSum = m.units_per_em != 0
                                ? static_cast<float>(m.ascent + m.descent) * px /
                                      static_cast<float>(m.units_per_em)
                                : px * 0.7f;
    const RectF phys = c.physical(box);
    const float baseline = phys.y + (phys.height + ascentSum) * 0.5f;
    c.glyphs.draw(p, run, phys.x, baseline, px, color, true);
}

float mono_prefix_width(UiContext& c, std::string_view text, float fontSize) {
    if (text.empty()) return 0.f;
    const auto& fonts = c.fontCollection(true);
    TextShapeParams params;
    params.direction = nuski::gfx::BidiDirection::Auto;
    const auto run = TextLayout::shape(text, fonts, fontSize, params, c.scale, 400u, false);
    const float scale = c.scale > 0.f ? c.scale : 1.f;
    return static_cast<float>(run.width() / static_cast<double>(scale));
}

RectF compute_scrollbar(RectF bounds, float scrollY, float contentH) noexcept {
    const float availH = std::max(0.f, bounds.height - 4.f);
    const float maxScroll = std::max(0.f, contentH - availH);
    if (maxScroll <= 0.f || availH <= 4.f) return {};
    const float handleH = std::min(availH, std::max((availH / contentH) * availH, 24.f));
    const float y = bounds.y + 2.f + (scrollY / maxScroll) * (availH - handleH);
    return {bounds.right() - kScrollbarWidth + 2.f, y, kScrollbarWidth - 4.f, handleH};
}

}  // namespace

class MarkdownHistoryView::HistoryListWidget final : public Widget {
public:
    HistoryListWidget() : Widget(SemanticRole::List, "History Snapshots") {
        states.focusable = true;
        semanticId = "markdownHistoryList";
        preferred = {200.f, 200.f};
        minSize = {140.f, 80.f};
    }

    nuski::Signal<std::size_t> selectedChanged;

    void set_labels(std::vector<std::string> labels) {
        labels_ = std::move(labels);
        hovered_row_ = std::string::npos;
        if (labels_.empty()) selected_row_ = std::string::npos;
        else if (selected_row_ >= labels_.size()) selected_row_ = 0;
        clamp_scroll();
    }

    void select(std::size_t index) {
        if (index >= labels_.size()) {
            selected_row_ = std::string::npos;
            return;
        }
        selected_row_ = index;
        ensure_row_visible(index);
    }

    SizeF measure(float availW, float availH) override {
        const float w = std::isfinite(availW) && availW > 0.f ? availW : 200.f;
        const float h = std::isfinite(availH) && availH > 0.f ? availH : 200.f;
        return sized({w, h});
    }

    CursorShape cursorShape() const override {
        return hovered_row_ < labels_.size() ? CursorShape::Pointer : CursorShape::Default;
    }

    void paint(Painter& p, UiContext& c) override {
        if (bounds.empty()) return;
        clamp_scroll();
        c.fill(p, bounds, c.theme.surfaceSunken, 6.f);
        c.outline(p, bounds, c.theme.border, 6.f);

        const RectF vp = viewport();
        p.pushClip(c.physical(vp));
        if (labels_.empty()) {
            c.text(p, {vp.x + 10.f, vp.y + 10.f, std::max(0.f, vp.width - 20.f), 22.f},
                   "No history", c.theme.textMuted, 13.f, false, true);
        } else {
            paint_rows(p, c, vp);
        }
        p.popClip();
        const RectF bar = compute_scrollbar(bounds, scroll_y_, content_height());
        if (!bar.empty()) c.fill(p, bar, c.theme.scrollbar, 3.f);
    }

    bool onPointer(const PointerButtonEvent& e, UiContext&) override {
        if (e.button != MouseButton::Left || !e.pressed) return false;
        const auto row = row_at(e.x, e.y);
        if (row >= labels_.size()) return true;
        if (row != selected_row_) {
            selected_row_ = row;
            ensure_row_visible(row);
            selectedChanged.emit(row);
        }
        return true;
    }

    bool onMove(const PointerMoveEvent& e, UiContext&) override {
        const auto next = row_at(e.x, e.y);
        const bool changed = next != hovered_row_;
        hovered_row_ = next;
        return changed;
    }

    bool onScroll(const ScrollEvent& e, UiContext&) override {
        if (!std::isfinite(e.deltaY) || max_scroll() <= 0.f) return false;
        const float next = std::clamp(scroll_y_ + e.deltaY, 0.f, max_scroll());
        if (next == scroll_y_) return false;
        scroll_y_ = next;
        return true;
    }

    bool onKey(const KeyEvent& e, UiContext&) override {
        if (labels_.empty()) return false;
        std::size_t next = selected_row_ < labels_.size() ? selected_row_ : 0;
        if (e.key == Key::Down) next = std::min(labels_.size() - 1, next + 1);
        else if (e.key == Key::Up) next = next > 0 ? next - 1 : 0;
        else if (e.key == Key::Home) next = 0;
        else if (e.key == Key::End) next = labels_.size() - 1;
        else return false;
        if (next != selected_row_) {
            selected_row_ = next;
            ensure_row_visible(next);
            selectedChanged.emit(next);
        }
        return true;
    }

private:
    float content_height() const noexcept {
        return static_cast<float>(labels_.size()) * kListRowHeight + 8.f;
    }

    float max_scroll() const noexcept {
        return std::max(0.f, content_height() - std::max(0.f, bounds.height - 2.f));
    }

    void clamp_scroll() noexcept {
        scroll_y_ = std::clamp(scroll_y_, 0.f, max_scroll());
    }

    void ensure_row_visible(std::size_t row) noexcept {
        const float top = 4.f + static_cast<float>(row) * kListRowHeight;
        const float bottom = top + kListRowHeight;
        const float vpH = std::max(0.f, bounds.height - 2.f);
        if (top < scroll_y_) scroll_y_ = top;
        else if (bottom > scroll_y_ + vpH) scroll_y_ = bottom - vpH;
        clamp_scroll();
    }

    RectF viewport() const noexcept {
        const float reserve = max_scroll() > 0.f ? kScrollbarWidth : 0.f;
        return {bounds.x + 1.f, bounds.y + 1.f,
                std::max(0.f, bounds.width - 2.f - reserve),
                std::max(0.f, bounds.height - 2.f)};
    }

    std::size_t row_at(float x, float y) const noexcept {
        const RectF vp = viewport();
        if (!nuski::ui::contains(vp, x, y)) return std::string::npos;
        const float relY = (y - vp.y) + scroll_y_ - 4.f;
        if (relY < 0.f) return std::string::npos;
        const auto idx = static_cast<std::size_t>(relY / kListRowHeight);
        return idx < labels_.size() ? idx : std::string::npos;
    }

    void paint_rows(Painter& p, UiContext& c, RectF vp) const {
        for (std::size_t i = 0; i < labels_.size(); ++i) {
            const float rowY = vp.y + 4.f + static_cast<float>(i) * kListRowHeight - scroll_y_;
            if (rowY + kListRowHeight < vp.y || rowY > vp.bottom()) continue;
            const RectF row{vp.x + 4.f, rowY, std::max(0.f, vp.width - 8.f), kListRowHeight - 2.f};
            const bool selected = i == selected_row_;
            if (selected) {
                c.fill(p, row, c.theme.selection, 5.f);
                c.fill(p, {row.x, row.y + 4.f, 3.f, std::max(0.f, row.height - 8.f)}, c.theme.accent, 1.5f);
            } else if (i == hovered_row_) {
                c.fill(p, row, c.theme.surfaceHover, 5.f);
            }
            const Color fg = selected ? c.theme.onSelection : c.theme.text;
            c.text(p, {row.x + 10.f, row.y, std::max(0.f, row.width - 16.f), row.height},
                   labels_[i], fg, 13.f, false, true);
        }
    }

    std::vector<std::string> labels_;
    std::size_t selected_row_{std::string::npos};
    std::size_t hovered_row_{std::string::npos};
    float scroll_y_{0.f};
};

class MarkdownHistoryView::HistoryViewerWidget final : public nuski::ui::ScrollArea {
public:
    HistoryViewerWidget() {
        role = SemanticRole::RichText;
        accessibleName = "History Diff Viewer";
        horizontalPolicy = ScrollPolicy::Auto;
        states.focusable = true;
        semanticId = "markdownHistoryView";
        flexGrow = 1.f;
    }

    void set_lines(std::vector<DiffLine> lines, bool diffMode) {
        lines_ = std::move(lines);
        diff_mode_ = diffMode;
        measured_width_ = -1.f;
        scrollTo(0.f);
        scrollToX(0.f);
        if (!bounds.empty()) arrange(bounds);
        rebuild_matches();
    }

    void set_find_query(std::string query) {
        find_query_ = std::move(query);
        active_match_ = 0;
        rebuild_matches();
        if (!matches_.empty()) scroll_to_line(matches_[0]);
    }

    const std::string& find_query() const noexcept { return find_query_; }
    std::size_t match_count() const noexcept { return matches_.size(); }

    bool find_next() {
        if (matches_.empty()) return false;
        active_match_ = (active_match_ + 1) % matches_.size();
        scroll_to_line(matches_[active_match_]);
        return true;
    }

    bool find_prev() {
        if (matches_.empty()) return false;
        active_match_ = active_match_ == 0 ? matches_.size() - 1 : active_match_ - 1;
        scroll_to_line(matches_[active_match_]);
        return true;
    }

    SizeF measure(float availW, float availH) override {
        const float w = std::isfinite(availW) && availW > 0.f ? availW : 320.f;
        const float h = std::isfinite(availH) && availH > 0.f ? availH : 200.f;
        return sized({w, h});
    }

    void paint(Painter& p, UiContext& c) override {
        if (bounds.empty()) return;
        if (measure_lines(c)) arrange(bounds);
        c.fill(p, bounds, c.theme.surface, 6.f);
        c.outline(p, bounds, c.theme.border, 6.f);

        const RectF vp = viewport();
        if (vp.empty()) return;
        p.pushClip(c.physical(vp));
        if (lines_.empty()) {
            c.text(p, {vp.x + 12.f, vp.y + 12.f, std::max(0.f, vp.width - 24.f), 22.f},
                   "Select a snapshot to inspect changes.", c.theme.textMuted, 13.f, false, true);
        } else {
            paint_visible_lines(p, c, vp);
        }
        p.popClip();
    }

    bool onKey(const KeyEvent& e, UiContext& c) override {
        if (e.key == Key::Down) return scrollTo(offset() + kDiffRowHeight);
        if (e.key == Key::Up) return scrollTo(offset() - kDiffRowHeight);
        if (e.key == Key::Right) return scrollToX(offsetX() + 48.f);
        if (e.key == Key::Left) return scrollToX(offsetX() - 48.f);
        return ScrollArea::onKey(e, c);
    }

private:
    float gutter_width() const noexcept {
        return diff_mode_ ? kGutterWidthDiff : kGutterWidthPlain;
    }

    bool measure_lines(UiContext& c) {
        const auto revision = c.fontCollection(true).revision();
        if (measured_width_ >= 0.f && font_revision_ == revision && scale_ == c.scale) return false;
        font_revision_ = revision;
        scale_ = c.scale;
        measured_width_ = 0.f;
        for (const auto& line : lines_) {
            measured_width_ = std::max(measured_width_, mono_prefix_width(c, line.text, kDiffFontSize));
        }
        return true;
    }

    float contentWidth(float, float) override {
        if (lines_.empty()) return 0.f;
        if (auto* ctx = contextPtr()) measure_lines(*ctx);
        if (measured_width_ < 0.f) {
            float estimate = 0.f;
            for (const auto& line : lines_) {
                estimate = std::max(estimate, static_cast<float>(line.text.size()) * kDiffFontSize);
            }
            return gutter_width() + 18.f + estimate;
        }
        return gutter_width() + 18.f + measured_width_;
    }

    float contentHeight(float, float) override {
        return static_cast<float>(lines_.size()) * kDiffRowHeight + 12.f;
    }

    void scroll_to_line(std::size_t lineIdx) {
        const float top = 6.f + static_cast<float>(lineIdx) * kDiffRowHeight;
        const float vpH = viewport().height;
        if (top < offset() || top + kDiffRowHeight > offset() + vpH) {
            scrollTo(top - vpH * 0.35f);
        }
        auto* ctx = contextPtr();
        if (!ctx || maximumX() <= 0.f) return;
        const auto& text = lines_[lineIdx].text;
        const auto pos = to_ascii_lower(text).find(to_ascii_lower(find_query_));
        if (pos == std::string::npos) return;
        const auto prefix = std::string_view(text).substr(0, pos);
        const float x = gutter_width() + 8.f + mono_prefix_width(*ctx, prefix, kDiffFontSize);
        const float end = x + mono_prefix_width(*ctx, find_query_, kDiffFontSize);
        if (x < offsetX() || end > offsetX() + viewport().width) scrollToX(x - 8.f);
    }

    RectF viewport() const noexcept {
        const float vertical = maximum() > 0.f ? gutter : 0.f;
        const float horizontal = maximumX() > 0.f ? gutter : 0.f;
        return {bounds.x + 1.f, bounds.y + 1.f,
                std::max(0.f, bounds.width - 2.f - vertical),
                std::max(0.f, bounds.height - 2.f - horizontal)};
    }

    void rebuild_matches() {
        matches_.clear();
        if (find_query_.empty()) return;
        const std::string needle = to_ascii_lower(find_query_);
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            if (to_ascii_lower(lines_[i].text).find(needle) != std::string::npos) {
                matches_.push_back(i);
            }
        }
        if (active_match_ >= matches_.size()) active_match_ = 0;
    }

    void paint_line_bg(Painter& p, UiContext& c, RectF row, DiffKind kind) const {
        if (!diff_mode_ || kind == DiffKind::Equal) return;
        const Color base = kind == DiffKind::Added ? c.theme.success : c.theme.danger;
        c.fill(p, row, nuski::blend(with_alpha(base, 36), c.theme.surface));
    }

    void paint_line_match(Painter& p, UiContext& c, std::size_t lineIdx, RectF textBox,
                          const std::string& text) const {
        if (find_query_.empty()) return;
        const std::string lower = to_ascii_lower(text);
        const std::string needle = to_ascii_lower(find_query_);
        const std::size_t pos = lower.find(needle);
        if (pos == std::string::npos) return;
        const float preW = mono_prefix_width(c, std::string_view(text).substr(0, pos), kDiffFontSize);
        const float matchW = mono_prefix_width(c, std::string_view(text).substr(pos, needle.size()),
                                               kDiffFontSize);
        const bool isActive = !matches_.empty() && matches_[active_match_] == lineIdx;
        const std::uint8_t alpha = isActive ? 130u : 72u;
        const Color hl = nuski::blend(with_alpha(c.theme.warning, alpha), c.theme.surface);
        c.fill(p, {textBox.x + preW, textBox.y + 1.f,
                   std::min(matchW, std::max(0.f, textBox.width - preW)),
                   std::max(0.f, textBox.height - 2.f)},
               hl, 2.f);
    }

    void paint_gutter(Painter& p, UiContext& c, RectF row, const DiffLine& line) const {
        if (diff_mode_) {
            const RectF oldRect{row.x + 4.f, row.y, 32.f, row.height};
            const RectF newRect{row.x + 38.f, row.y, 32.f, row.height};
            const RectF signRect{row.x + 72.f, row.y, 10.f, row.height};
            draw_mono_text(p, c, oldRect, format_line_num(line.oldLine), c.theme.textMuted, 12.f);
            draw_mono_text(p, c, newRect, format_line_num(line.newLine), c.theme.textMuted, 12.f);
            const char* sign = line.kind == DiffKind::Added ? "+"
                               : (line.kind == DiffKind::Removed ? "-" : " ");
            const Color signColor = line.kind == DiffKind::Added ? c.theme.success
                                    : (line.kind == DiffKind::Removed ? c.theme.danger : c.theme.textMuted);
            draw_mono_text(p, c, signRect, sign, signColor, kDiffFontSize);
            return;
        }
        draw_mono_text(p, c, {row.x + 6.f, row.y, 34.f, row.height},
                       format_line_num(line.oldLine), c.theme.textMuted, 12.f);
    }

    void paint_visible_lines(Painter& p, UiContext& c, RectF vp) const {
        const float gutterW = gutter_width();
        const float left = vp.x - offsetX();
        const float width = std::max(vp.width, gutterW + 16.f + measured_width_);
        const std::size_t first = static_cast<std::size_t>(std::max(0.f, (offset() - 6.f) / kDiffRowHeight));
        const std::size_t visibleCount = static_cast<std::size_t>(vp.height / kDiffRowHeight) + 2u;
        const std::size_t end = std::min(lines_.size(), first + visibleCount);

        c.fill(p, {left + gutterW, vp.y, 1.f, vp.height}, c.theme.divider);
        for (std::size_t i = first; i < end; ++i) {
            const float rowY = vp.y + 6.f + static_cast<float>(i) * kDiffRowHeight - offset();
            const RectF row{left, rowY, width, kDiffRowHeight};
            const auto& line = lines_[i];
            paint_line_bg(p, c, row, line.kind);
            paint_gutter(p, c, row, line);
            const RectF textBox{left + gutterW + 8.f, rowY, width - gutterW - 14.f, kDiffRowHeight};
            paint_line_match(p, c, i, textBox, line.text);
            const Color fg = (!diff_mode_ || line.kind != DiffKind::Equal)
                                 ? c.theme.text
                                 : c.theme.textSecondary;
            draw_mono_text(p, c, textBox, line.text, fg, kDiffFontSize);
        }
    }

    std::vector<DiffLine> lines_;
    bool diff_mode_{true};
    float measured_width_{-1.f};
    float scale_{0.f};
    std::uint64_t font_revision_{0};
    std::string find_query_;
    std::vector<std::size_t> matches_;
    std::size_t active_match_{0};
};

MarkdownHistoryView::MarkdownHistoryView() : FlexBox(Direction::Row, 8.f, 4.f) {
    semanticId = "markdownHistory";
    flexGrow = 1.f;

    auto& leftPane = emplace<FlexBox>(Direction::Column, 4.f, 0.f);
    leftPane.preferred = {210.f, 0.f};
    leftPane.minSize = {150.f, 0.f};
    leftPane.maxSize = {280.f, 1e6f};
    leftPane.flexShrink = 0.f;

    auto& listHeader = leftPane.emplace<Label>("Snapshots", 13.f, true);
    listHeader.flexShrink = 0.f;
    auto& list = leftPane.emplace<HistoryListWidget>();
    list.flexGrow = 1.f;
    list_ = &list;

    auto& rightPane = emplace<FlexBox>(Direction::Column, 6.f, 0.f);
    rightPane.flexGrow = 1.f;

    auto& topBar = rightPane.emplace<FlexBox>(Direction::Row, 8.f, 0.f);
    topBar.align = nuski::ui::Align::Center;
    topBar.flexShrink = 0.f;
    auto& title = topBar.emplace<Label>("No history snapshots", 13.f, true);
    title.flexGrow = 1.f;
    title_label_ = &title;

    auto& modeBtn = topBar.emplace<Button>("Diff", ButtonVariant::Tonal);
    modeBtn.semanticId = "markdownHistoryModeToggle";
    modeBtn.tooltip = "Toggle between unified line diff and full snapshot text";
    modeBtn.flexShrink = 0.f;
    mode_button_ = &modeBtn;

    auto& viewer = rightPane.emplace<HistoryViewerWidget>();
    viewer_ = &viewer;

    keep(list_->selectedChanged.connect([this](std::size_t idx) { select_entry(idx); }));
    keep(mode_button_->clicked.connect([this] { set_show_diff(!show_diff_); }));
    update_mode_button();
}

void MarkdownHistoryView::set_entries(const std::vector<HistoryEntry>& entries) {
    entries_ = entries;
    std::vector<std::string> labels;
    labels.reserve(entries_.size());
    for (const auto& entry : entries_) labels.push_back(entry.label);
    list_->set_labels(std::move(labels));
    if (entries_.empty()) {
        selected_index_ = std::string::npos;
    } else {
        selected_index_ = 0;
        list_->select(0);
    }
    refresh_viewer();
}

void MarkdownHistoryView::set_current_markdown(std::string markdown) {
    current_markdown_ = std::move(markdown);
    refresh_viewer();
}

void MarkdownHistoryView::select_entry(std::size_t index) {
    if (index >= entries_.size()) {
        selected_index_ = std::string::npos;
        refresh_viewer();
        return;
    }
    selected_index_ = index;
    list_->select(index);
    refresh_viewer();
}

void MarkdownHistoryView::set_show_diff(bool show_diff) {
    if (show_diff_ == show_diff) return;
    show_diff_ = show_diff;
    update_mode_button();
    refresh_viewer();
}

void MarkdownHistoryView::set_find_query(std::string query) {
    viewer_->set_find_query(std::move(query));
}

const std::string& MarkdownHistoryView::find_query() const noexcept {
    return viewer_->find_query();
}

std::size_t MarkdownHistoryView::find_match_count() const noexcept {
    return viewer_->match_count();
}

bool MarkdownHistoryView::find_next() {
    return viewer_->find_next();
}

bool MarkdownHistoryView::find_prev() {
    return viewer_->find_prev();
}

bool MarkdownHistoryView::has_focus_within(const UiContext* ctx) const noexcept {
    if (ctx == nullptr) return false;
    const Widget* focused = ctx->focused();
    return focused != nullptr && focused->within(*this);
}

void MarkdownHistoryView::refresh_viewer() {
    if (selected_index_ >= entries_.size()) {
        title_label_->accessibleName = "No history snapshots";
        viewer_->set_lines({}, show_diff_);
        return;
    }
    const auto& entry = entries_[selected_index_];
    title_label_->accessibleName = entry.label;
    if (show_diff_) {
        viewer_->set_lines(markdown_diff(entry.markdown, current_markdown_), true);
    } else {
        viewer_->set_lines(snapshot_lines(entry.markdown), false);
    }
}

void MarkdownHistoryView::update_mode_button() {
    if (mode_button_ == nullptr) return;
    mode_button_->accessibleName = show_diff_ ? "Show Snapshot" : "Show Diff";
}

}  // namespace todobench
