// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/markdown_visual_view.h"

#include <nuski/desktop/open_external.h>
#include <nuski/gfx/text_layout.h>
#include <nuski/ui/text_controls.h>
#include <nuski/ui/ui_context.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string_view>
#include <utility>

namespace todobench {
namespace {

using nuski::Color;
using nuski::gfx::Image;
using nuski::gfx::ShapedRun;
using nuski::gfx::TextLayout;
using nuski::gfx::TextShapeParams;
using nuski::ui::Painter;
using nuski::ui::RectF;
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

constexpr float kCanvasPadX = 14.f;
constexpr float kCanvasPadY = 12.f;
constexpr float kBlockGap = 10.f;
constexpr float kScrollbarWidth = 10.f;
constexpr float kBodyFontSize = 14.f;
constexpr float kCodeFontSize = 13.f;
constexpr float kCheckboxSize = 18.f;
constexpr float kListIndent = 26.f;
constexpr float kQuotePadLeft = 14.f;
constexpr float kQuotePadY = 8.f;
constexpr float kCodePadX = 12.f;
constexpr float kCodePadY = 10.f;
constexpr float kTableCellPadX = 8.f;
constexpr float kTableCellPadY = 6.f;
constexpr float kBannerPadY = 8.f;
constexpr float kMaxInlineImageHeight = 320.f;
constexpr unsigned kMaxDecodedImageDim = 1024u;
constexpr std::uintmax_t kMaxImageFileBytes = 32u * 1024u * 1024u;

float heading_font_size(int level) noexcept {
    constexpr float kSizes[] = {24.f, 20.f, 17.f, 15.f, 14.f, 13.f};
    const int idx = std::clamp(level, 1, 6) - 1;
    return kSizes[idx];
}

float line_height_for(float fontSize) noexcept {
    return std::ceil(fontSize * 1.45f);
}

Color with_alpha(Color c, std::uint8_t alpha) noexcept {
    return {c.r, c.g, c.b, alpha};
}

bool has_style(MdStyle style, MdStyle flag) noexcept {
    return (static_cast<unsigned>(style) & static_cast<unsigned>(flag)) != 0u;
}

bool should_wrap_piece(float x, float startX, float width, float maxRight,
                       std::string_view piece) noexcept {
    return x > startX && x + width > maxRight && piece != " ";
}

std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string_view safe_slice(const std::string& src, std::size_t start, std::size_t end) noexcept {
    if (start >= src.size() || start >= end) return {};
    return std::string_view(src).substr(start, std::min(end, src.size()) - start);
}

bool is_undo_shortcut(const KeyEvent& e) noexcept {
    const bool shift = (e.mods & nuski::window::ModShift) != 0;
    return e.key == Key::Z && !shift;
}

bool is_redo_shortcut(const KeyEvent& e) noexcept {
    const bool shift = (e.mods & nuski::window::ModShift) != 0;
    return (e.key == Key::Z && shift) || e.key == Key::Y;
}

bool has_primary_modifier(std::uint8_t mods) noexcept {
    return (mods & (nuski::window::ModCtrl | nuski::window::ModSuper)) != 0;
}

bool is_remote_or_disallowed_target(std::string_view target) noexcept {
    if (target.empty() || target.starts_with("//")) return true;
    if (target.find("://") != std::string_view::npos) return true;
    const auto lower = to_ascii_lower(target.substr(0, std::min<std::size_t>(target.size(), 12)));
    return lower.starts_with("http:") || lower.starts_with("https:") ||
           lower.starts_with("data:") || lower.starts_with("mailto:") ||
           lower.starts_with("file:");
}

bool is_safe_external_url(std::string_view url) noexcept {
    const auto lower = to_ascii_lower(url.substr(0, std::min<std::size_t>(url.size(), 8)));
    return lower.starts_with("http://") || lower.starts_with("https://") || lower.starts_with("mailto:");
}

bool path_within_base(const std::filesystem::path& base, const std::filesystem::path& candidate) {
    auto bit = base.begin();
    auto cit = candidate.begin();
    for (; bit != base.end() && cit != candidate.end(); ++bit, ++cit) {
        if (*bit != *cit) return false;
    }
    return bit == base.end();
}

std::optional<std::filesystem::path> resolve_safe_local_image(const std::filesystem::path& baseDir,
                                                              std::string_view target) {
    if (baseDir.empty() || is_remote_or_disallowed_target(target)) return std::nullopt;
    const std::filesystem::path rel = std::filesystem::path(target).lexically_normal();
    if (rel.empty() || rel.has_root_path() || *rel.begin() == "..") return std::nullopt;
    std::error_code ec;
    const auto base = std::filesystem::canonical(baseDir, ec);
    if (ec) return std::nullopt;
    const auto candidate = std::filesystem::canonical(base / rel, ec);
    if (ec || !path_within_base(base, candidate)) return std::nullopt;
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) return std::nullopt;
    const auto size = std::filesystem::file_size(candidate, ec);
    if (ec || size == 0 || size > kMaxImageFileBytes) return std::nullopt;
    return candidate;
}

Image downscale_image(const Image& src, unsigned maxDim) {
    const unsigned largest = std::max(src.width, src.height);
    if (largest <= maxDim || src.width == 0 || src.height == 0) return src;
    const double scale = static_cast<double>(maxDim) / static_cast<double>(largest);
    const unsigned dstW = std::max(1u, static_cast<unsigned>(std::lround(src.width * scale)));
    const unsigned dstH = std::max(1u, static_cast<unsigned>(std::lround(src.height * scale)));
    Image dst{dstW, dstH, std::vector<std::uint8_t>(std::size_t(dstW) * dstH * 4u, 0)};
    for (unsigned y = 0; y < dstH; ++y) {
        const unsigned sy = std::min(src.height - 1u, (y * src.height) / dstH);
        for (unsigned x = 0; x < dstW; ++x) {
            const unsigned sx = std::min(src.width - 1u, (x * src.width) / dstW);
            const std::size_t si = (std::size_t(sy) * src.width + sx) * 4u;
            const std::size_t di = (std::size_t(y) * dstW + x) * 4u;
            for (std::size_t c = 0; c < 4u; ++c) dst.pixels[di + c] = src.pixels[si + c];
        }
    }
    return dst;
}

std::optional<Image> decode_image_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    if (bytes.size() < 4) return std::nullopt;
    std::optional<Image> decoded;
    if (bytes[0] == 0x89u && bytes[1] == 0x50u && bytes[2] == 0x4Eu && bytes[3] == 0x47u) {
        decoded = nuski::gfx::decodePng(bytes);
    } else if (bytes[0] == 0xFFu && bytes[1] == 0xD8u && bytes[2] == 0xFFu) {
        decoded = nuski::gfx::decodeJpeg(bytes);
    }
    if (!decoded || decoded->width == 0 || decoded->height == 0) return std::nullopt;
    return downscale_image(*decoded, kMaxDecodedImageDim);
}

TextShapeParams default_shape_params(const UiContext& c) noexcept {
    TextShapeParams params;
    params.direction = c.baseDirection == nuski::ui::LayoutDirection::Rtl
                           ? nuski::gfx::BidiDirection::Rtl
                           : nuski::gfx::BidiDirection::Auto;
    return params;
}

ShapedRun shape_styled(const UiContext& c, std::string_view text, float fontSize, bool bold,
                       bool italic, bool monospace) {
    const auto& fonts = c.fontCollection(monospace);
    const std::uint16_t weight = bold ? 700u : 400u;
    return TextLayout::shape(text, fonts, fontSize, default_shape_params(c), c.scale, weight, italic);
}

float measure_styled_width(UiContext* ctx, std::string_view text, float fontSize, bool bold,
                           bool italic, bool monospace) {
    if (text.empty()) return 0.f;
    if (ctx == nullptr) return static_cast<float>(text.size()) * fontSize * (monospace ? 0.6f : 0.54f);
    const auto run = shape_styled(*ctx, text, fontSize, bold, italic, monospace);
    const float scale = ctx->scale > 0.f ? ctx->scale : 1.f;
    return static_cast<float>(run.width() / static_cast<double>(scale));
}

void draw_styled_text(Painter& p, UiContext& c, RectF box, std::string_view text, Color color,
                      float fontSize, bool bold, bool italic, bool monospace) {
    if (text.empty() || box.empty()) return;
    const auto run = shape_styled(c, text, fontSize, bold, italic, monospace);
    const auto& fonts = c.fontCollection(monospace);
    const auto m = fonts.primary().metrics();
    const float px = fontSize * c.scale;
    const float ascentSum = m.units_per_em != 0
                                ? static_cast<float>(m.ascent + m.descent) * px /
                                      static_cast<float>(m.units_per_em)
                                : px * 0.7f;
    const RectF phys = c.physical(box);
    const float baseline = phys.y + (phys.height + ascentSum) * 0.5f;
    c.glyphs.draw(p, run, phys.x, baseline, px, color, monospace);
}

void draw_checkmark(Painter& p, UiContext& c, RectF box, Color color) {
    const RectF r = c.physical(box);
    const auto col = UiContext::rgba(color);
    const float stroke = std::max(1.0f, 1.15f * c.scale);
    const nuski::gfx::Vec2 a{r.x + r.width * 0.24f, r.y + r.height * 0.54f};
    const nuski::gfx::Vec2 mid{r.x + r.width * 0.43f, r.y + r.height * 0.72f};
    const nuski::gfx::Vec2 b{r.x + r.width * 0.76f, r.y + r.height * 0.30f};
    p.drawCapsule(a, mid, stroke, col);
    p.drawCapsule(mid, b, stroke, col);
}

std::vector<std::string> split_code_lines(std::string_view code) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= code.size()) {
        const auto nl = code.find('\n', pos);
        auto line = nl == std::string_view::npos ? code.substr(pos) : code.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lines.emplace_back(line);
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    if (!lines.empty() && lines.back().empty() && !code.empty() && code.back() == '\n') {
        lines.pop_back();
    }
    if (lines.empty()) lines.emplace_back();
    return lines;
}

std::string_view newline_for(std::string_view document) {
    const auto pos = document.find_first_of("\r\n");
    if (pos == document.npos || document[pos] == '\n') return "\n";
    return document.substr(pos).starts_with("\r\n") ? "\r\n" : "\r";
}

std::string append_separator(std::string_view source) {
    if (source.empty()) return {};
    const auto newline = newline_for(source);
    if (!source.ends_with(newline)) return std::string(newline).append(newline);
    source.remove_suffix(newline.size());
    return source.ends_with(newline) ? std::string{} : std::string(newline);
}

bool is_inline_space(char c) noexcept {
    return c == ' ' || c == '\t';
}

bool is_line_break(char c) noexcept {
    return c == '\n' || c == '\r';
}

bool is_word_char(char c) noexcept {
    return !is_inline_space(c) && !is_line_break(c);
}

std::vector<std::string> split_inline_words(std::string_view text, bool preserveNewlines) {
    std::vector<std::string> pieces;
    std::size_t i = 0;
    while (i < text.size()) {
        if (is_line_break(text[i])) {
            if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            pieces.emplace_back(preserveNewlines ? "\n" : " ");
            ++i;
            continue;
        }
        if (is_inline_space(text[i])) {
            while (i < text.size() && is_inline_space(text[i])) ++i;
            pieces.emplace_back(" ");
            continue;
        }
        const std::size_t start = i;
        while (i < text.size() && is_word_char(text[i])) ++i;
        pieces.emplace_back(text.substr(start, i - start));
    }
    return pieces;
}

std::vector<std::string> run_pieces(std::string_view slice, bool isCode, bool preserveNewlines) {
    if (isCode) return {std::string(slice)};
    return split_inline_words(slice, preserveNewlines);
}

bool contains_case_insensitive(std::string_view haystack, std::string_view lowerNeedle) {
    if (lowerNeedle.empty() || haystack.size() < lowerNeedle.size()) return false;
    return to_ascii_lower(haystack).find(lowerNeedle) != std::string::npos;
}

SizeF fit_image_size(unsigned imgW, unsigned imgH, float maxWidth, float maxHeight) noexcept {
    if (imgW == 0 || imgH == 0) return {std::min(maxWidth, 160.f), 32.f};
    const float w = static_cast<float>(imgW);
    const float h = static_cast<float>(imgH);
    const float scaleW = maxWidth > 0.f ? std::min(1.f, maxWidth / w) : 1.f;
    const float scaleH = maxHeight > 0.f ? std::min(1.f, maxHeight / h) : 1.f;
    const float scale = std::min(scaleW, scaleH);
    return {std::max(16.f, std::floor(w * scale)), std::max(16.f, std::floor(h * scale))};
}

}  // namespace

namespace markdown_text {
namespace {

// Each of these sequences occupies one byte in TextEdit.
std::size_t break_width(std::string_view s) {
    if (s.starts_with("\r\n") || s.starts_with("\xc2\x85")) return 2;
    if (s.starts_with("\xe2\x80\xa8") || s.starts_with("\xe2\x80\xa9")) return 3;
    return s.starts_with('\r') || s.starts_with('\n') ? 1 : 0;
}

constexpr std::string_view special = "\r\xc2\xe2";

}  // namespace

std::size_t source_offset(std::string_view source, std::size_t editorOffset) {
    editorOffset = std::min(editorOffset, source.size());
    std::size_t pos = 0;
    while ((pos = source.find_first_of(special, pos)) < editorOffset) {
        const auto width = std::max<std::size_t>(1, break_width(source.substr(pos)));
        editorOffset += width - 1;
        pos += width;
    }
    return std::min(editorOffset, source.size());
}

std::size_t editor_offset(std::string_view source, std::size_t sourceOffset) {
    sourceOffset = std::min(sourceOffset, source.size());
    std::size_t offset = sourceOffset;
    std::size_t pos = 0;
    while ((pos = source.find_first_of(special, pos)) < sourceOffset) {
        const auto width = std::max<std::size_t>(1, break_width(source.substr(pos)));
        offset -= std::min(width - 1, sourceOffset - pos);
        pos += width;
    }
    return offset;
}

std::string restore_endings(std::string_view text, std::string_view previous,
                            std::string_view document) {
    const auto newline = newline_for(document);
    if (newline == "\n" && previous.find_first_of(special) == previous.npos) return std::string(text);

    // Keep the exact endings on either side of the edit, including mixed files.
    std::string normalized;
    normalized.reserve(previous.size());
    for (std::size_t pos = 0; pos < previous.size();) {
        const auto width = break_width(previous.substr(pos));
        normalized.push_back(width ? '\n' : previous[pos]);
        pos += width ? width : 1;
    }
    if (normalized == text) return std::string(previous);
    std::string_view old(normalized);
    const auto common = std::mismatch(old.begin(), old.end(), text.begin(), text.end());
    const auto start = static_cast<std::size_t>(common.first - old.begin());
    old.remove_prefix(start);
    text.remove_prefix(start);
    const auto tail = std::mismatch(old.rbegin(), old.rend(), text.rbegin(), text.rend());
    const auto count = static_cast<std::size_t>(tail.first - old.rbegin());
    text.remove_suffix(count);
    const auto prefix = source_offset(previous, start);
    const auto suffix = source_offset(previous, normalized.size() - count);
    std::string result(previous.substr(0, prefix));
    for (char ch : text) {
        if (ch == '\n') result.append(newline);
        else result.push_back(ch);
    }
    result.append(previous.substr(suffix));
    return result;
}

}  // namespace markdown_text

class MarkdownVisualView::InlineBlockEditor final : public nuski::ui::TextEdit {
public:
    InlineBlockEditor() {
        wordWrap = true;
        visible = false;
        semanticId = "markdownVisualInlineEdit";
        keep(changed.connect([this](const std::string&) { ++revision_; }));
    }

    std::function<void()> onCommit;
    std::function<bool(const Image&)> onPasteImage;
    std::function<bool()> onUndo;
    std::function<bool()> onRedo;

    bool onKey(const KeyEvent& e, UiContext& c) override {
        if (e.key == Key::Escape) {
            if (onCommit) onCommit();
            return true;
        }
        if (e.key == Key::Return && has_primary_modifier(e.mods)) {
            if (onCommit) onCommit();
            return true;
        }
        if (e.key == Key::V && has_primary_modifier(e.mods) && try_paste_image(c)) return true;
        if (has_primary_modifier(e.mods) && try_undo_redo(e)) return true;
        return TextEdit::onKey(e, c);
    }

    void onFocus(bool focused) override {
        if (!focused && visible && onCommit) onCommit();
        TextEdit::onFocus(focused);
    }

    bool showFocusRing(const UiContext&) const override { return false; }

    void paint(Painter& p, UiContext& c) override {
        // TextEdit draws its own rounded frame outside the padded text area.
        p.pushClip(c.physical(nuski::ui::inset(bounds, 4.f, 4.f)));
        TextEdit::paint(p, c);
        p.popClip();
    }

private:
    bool try_paste_image(UiContext& c) const {
        if (!onPasteImage || c.window == nullptr) return false;
        const auto img = c.window->clipboardImage();
        return img && onPasteImage(*img);
    }

    bool try_undo_redo(const KeyEvent& e) {
        const auto before = revision_;
        if (is_undo_shortcut(e)) {
            undo();
            return revision_ != before || (onUndo && onUndo());
        }
        if (is_redo_shortcut(e)) {
            redo();
            return revision_ != before || (onRedo && onRedo());
        }
        return false;
    }

    std::uint64_t revision_{0};
};

MarkdownVisualView::MarkdownVisualView() : Widget(nuski::ui::SemanticRole::RichText, "Markdown Visual") {
    states.focusable = true;
    semanticId = "markdownVisual";
    auto& editor = emplace<InlineBlockEditor>();
    inline_editor_ = &editor;
    inline_editor_->onCommit = [this] { commit_active_edit(); };
    inline_editor_->onPasteImage = [this](const Image& img) {
        return paste_image_handler_ && paste_image_handler_(img);
    };
    inline_editor_->onUndo = [this] { return undo_handler_ && undo_handler_(); };
    inline_editor_->onRedo = [this] { return redo_handler_ && redo_handler_(); };
}

void MarkdownVisualView::set_markdown(const std::string& markdown) {
    cancel_active_edit();
    load_source(markdown);
    has_last_selection_ = false;
    last_sel_start_ = model_.source.size();
    last_sel_end_ = model_.source.size();
}

void MarkdownVisualView::load_source(std::string markdown) {
    layouts_.clear();
    link_hits_.clear();
    find_matches_.clear();
    changed_checkbox_.reset();
    model_.load(std::move(markdown));
    checkbox_blocks_.clear();
    for (std::size_t i = 0; i < model_.blocks.size(); ++i) {
        const auto& block = model_.blocks[i];
        if (block.kind == MdBlockKind::TaskItem) checkbox_blocks_.emplace(block.checkboxByte, i);
    }
    invalidate_layout();
}

MarkdownEdit MarkdownVisualView::draft_edit() const {
    const auto slice = safe_slice(model_.source, edit_src_start_, edit_src_end_);
    const auto replacement = markdown_text::restore_endings(inline_editor_->text(), slice, model_.source);
    const auto separator = editing_append_ && !replacement.empty() ? append_separator(model_.source)
                                                                  : std::string{};
    const auto base = edit_src_start_ + separator.size();
    auto result = model_.source.substr(0, edit_src_start_);
    result.append(separator).append(replacement).append(model_.source, edit_src_end_);
    const auto a = markdown_text::source_offset(replacement, inline_editor_->anchor());
    const auto b = markdown_text::source_offset(replacement, inline_editor_->cursor());
    return {std::move(result), base + std::min(a, b), base + std::max(a, b)};
}

std::string MarkdownVisualView::effective_markdown() const {
    if (!editing_active_) return model_.source;
    return draft_edit().newMarkdown;
}

void MarkdownVisualView::set_editable(bool editable) {
    editable_ = editable;
    if (!editable_ && editing_active_) commit_active_edit();
}

void MarkdownVisualView::set_visual_supported(bool supported, std::string message) {
    if (visual_supported_ == supported && validation_message_ == message) return;
    visual_supported_ = supported;
    validation_message_ = std::move(message);
    tooltip = visual_supported_ ? std::string{} : validation_message_;
    if (!visual_supported_ && editing_active_) cancel_active_edit();
    invalidate_layout();
}

void MarkdownVisualView::set_task_directory(const std::filesystem::path& directory) {
    if (task_directory_ == directory) return;
    task_directory_ = directory;
    image_cache_.clear();
    invalidate_layout();
}

void MarkdownVisualView::set_find_query(std::string query, bool reveal) {
    find_query_ = std::move(query);
    active_find_index_ = 0;
    if (!find_query_.empty()) ensure_layout(contextPtr());
    rebuild_find_matches();
    if (reveal && !find_matches_.empty()) {
        scroll_into_view(find_matches_[0].contentY, find_matches_[0].contentHeight);
    }
}

bool MarkdownVisualView::find_next() {
    if (find_matches_.empty()) return false;
    active_find_index_ = (active_find_index_ + 1) % find_matches_.size();
    const auto& match = find_matches_[active_find_index_];
    scroll_into_view(match.contentY, match.contentHeight);
    return true;
}

bool MarkdownVisualView::find_prev() {
    if (find_matches_.empty()) return false;
    active_find_index_ = active_find_index_ == 0 ? find_matches_.size() - 1 : active_find_index_ - 1;
    const auto& match = find_matches_[active_find_index_];
    scroll_into_view(match.contentY, match.contentHeight);
    return true;
}

bool MarkdownVisualView::toggle_checkbox_at_byte(std::size_t checkbox_byte) {
    if (!editable_ || !visual_supported_) return false;
    const auto it = checkbox_blocks_.find(checkbox_byte);
    if (it == checkbox_blocks_.end() || !todobench::toggle_checkbox(model_.source, checkbox_byte)) {
        return false;
    }
    const auto index = it->second;
    auto& block = model_.blocks[index];
    block.checked = model_.source[checkbox_byte] == 'x';
    if (index < layouts_.size() && layouts_[index].checkbox) {
        layouts_[index].checkbox->checked = block.checked;
    }
    changed_checkbox_ = checkbox_byte;
    sourceChanged.emit(model_.source);
    return true;
}

void MarkdownVisualView::commit_active_edit() {
    if (!editing_active_ || committing_edit_ || inline_editor_ == nullptr) return;
    committing_edit_ = true;
    auto draft = draft_edit();
    const bool changed = draft.newMarkdown != model_.source;
    has_last_selection_ = true;
    last_sel_start_ = draft.newSelStart;
    last_sel_end_ = draft.newSelEnd;
    editing_active_ = false;
    editing_append_ = false;
    editing_block_index_ = std::string::npos;
    inline_editor_->visible = false;
    if (auto* ctx = contextPtr(); ctx != nullptr && ctx->focused() == inline_editor_) {
        ctx->focus(this);
    }
    if (changed) load_source(std::move(draft.newMarkdown));
    committing_edit_ = false;
    if (changed) sourceChanged.emit(model_.source);
}

void MarkdownVisualView::cancel_active_edit() {
    editing_active_ = false;
    editing_append_ = false;
    editing_block_index_ = std::string::npos;
    inline_editor_->visible = false;
    if (auto* ctx = contextPtr(); ctx != nullptr && ctx->focused() == inline_editor_) {
        ctx->focus(this);
    }
    if (!inline_editor_->text().empty()) inline_editor_->setText({});
}

bool MarkdownVisualView::has_focus_within(const UiContext* ctx) const noexcept {
    if (ctx == nullptr) return false;
    const Widget* focused = ctx->focused();
    return focused != nullptr && focused->within(*this);
}

std::pair<std::size_t, std::size_t> MarkdownVisualView::canonical_selection() const {
    if (editing_active_) {
        const auto draft = draft_edit();
        return {draft.newSelStart, draft.newSelEnd};
    }
    const std::size_t limit = model_.source.size();
    return {std::min(last_sel_start_, limit), std::min(last_sel_end_, limit)};
}

void MarkdownVisualView::focus_block_for_offset(std::size_t byte_offset, std::size_t sel_start,
                                                std::size_t sel_end) {
    if (!editable_ || !visual_supported_) return;
    ensure_layout(contextPtr());
    std::optional<std::size_t> match;
    for (std::size_t i = 0; i < model_.blocks.size(); ++i) {
        const auto& b = model_.blocks[i];
        if (byte_offset >= b.srcStart && byte_offset < b.srcEnd) {
            match = i;
            break;
        }
        if (byte_offset == b.srcEnd && !match) match = i;
    }
    if (match) {
        const auto& b = model_.blocks[*match];
        const std::size_t blockLen = b.srcEnd - b.srcStart;
        const std::size_t relStart = sel_start > b.srcStart ? std::min(sel_start - b.srcStart, blockLen) : 0;
        const std::size_t relEnd = sel_end > b.srcStart ? std::min(sel_end - b.srcStart, blockLen) : 0;
        begin_edit_block(*match, contextPtr(), std::make_pair(relStart, relEnd));
        return;
    }
    last_sel_start_ = std::min(sel_start, model_.source.size());
    last_sel_end_ = std::min(sel_end, model_.source.size());
}

void MarkdownVisualView::set_paste_image_handler(std::function<bool(const Image&)> handler) {
    paste_image_handler_ = std::move(handler);
}

void MarkdownVisualView::set_link_interceptor(std::function<bool(const std::string&)> interceptor) {
    link_interceptor_ = std::move(interceptor);
}

void MarkdownVisualView::set_undo_redo_handlers(std::function<bool()> on_undo,
                                                std::function<bool()> on_redo) {
    undo_handler_ = std::move(on_undo);
    redo_handler_ = std::move(on_redo);
}

SizeF MarkdownVisualView::measure(float availW, float availH) {
    const float w = std::isfinite(availW) && availW > 0.f ? availW : 320.f;
    const float h = std::isfinite(availH) && availH > 0.f ? availH : 240.f;
    return sized({w, h});
}

void MarkdownVisualView::arrange(RectF box) {
    setBounds(box);
    ensure_layout(contextPtr());
    clamp_scroll();
    position_inline_editor();
}

Widget* MarkdownVisualView::hitTest(float x, float y) {
    if (!visible || !nuski::ui::contains(bounds, x, y)) return nullptr;
    if (editing_active_ && inline_editor_ != nullptr && inline_editor_->visible &&
        nuski::ui::contains(viewport_rect(), x, y) &&
        nuski::ui::contains(inline_editor_->bounds, x, y)) {
        return inline_editor_->hitTest(x, y);
    }
    return this;
}

CursorShape MarkdownVisualView::cursorShape() const {
    if (!interactive()) return CursorShape::Default;
    if (!hovered_link_.empty() || hovering_checkbox_) return CursorShape::Pointer;
    if (hovering_editable_block_ && editable_ && visual_supported_) return CursorShape::Text;
    return CursorShape::Default;
}

void MarkdownVisualView::paint(Painter& p, UiContext& c) {
    if (bounds.empty()) return;
    ensure_layout(&c);
    clamp_scroll();
    position_inline_editor();

    c.fill(p, bounds, c.theme.surface, 6.f);
    c.outline(p, bounds, c.theme.border, 6.f);

    const RectF vp = viewport_rect();
    if (vp.empty()) return;
    p.pushClip(c.physical(vp));
    if (!visual_supported_) paint_banner(p, c);

    const float offsetY = vp.y - scroll_y_;
    if (layouts_.empty() && !editing_active_) {
        const std::string_view hint = editable_ && visual_supported_
                                          ? "Click here to write notes..."
                                          : "No notes";
        c.text(p, {vp.x + kCanvasPadX, offsetY + banner_height_ + kCanvasPadY,
                   std::max(0.f, vp.width - 2.f * kCanvasPadX), 22.f},
               hint, c.theme.textMuted, kBodyFontSize, false, true);
    }
    const auto first = std::lower_bound(layouts_.begin(), layouts_.end(), scroll_y_ - 4.f,
        [](const BlockLayout& block, float y) { return block.rect.bottom() < y; });
    for (auto it = first; it != layouts_.end(); ++it) {
        const auto& layout = *it;
        if (offsetY + layout.rect.y > vp.bottom() + 4.f) break;
        if (editing_active_ && layout.blockIndex == editing_block_index_) continue;
        paint_block(p, c, layout);
    }
    p.popClip();
}

void MarkdownVisualView::paintChildren(Painter& p, UiContext& c) {
    if (!editing_active_ || inline_editor_ == nullptr || !inline_editor_->visible) return;
    const RectF vp = viewport_rect();
    if (vp.empty()) return;
    p.pushClip(c.physical(vp));
    Widget::paintChildren(p, c);
    p.popClip();
}

void MarkdownVisualView::paintForeground(Painter& p, UiContext& c) {
    if (max_scroll() <= 0.f) return;
    const RectF handle = scrollbar_handle();
    if (handle.empty()) return;
    const Color barColor = scrollbar_dragging_ ? c.theme.textMuted : c.theme.scrollbar;
    c.fill(p, handle, barColor, 3.f);
}

bool MarkdownVisualView::onPointer(const PointerButtonEvent& e, UiContext& c) {
    if (e.button != MouseButton::Left) return false;
    if (!e.pressed) {
        scrollbar_dragging_ = false;
        states.pressed = false;
        return true;
    }
    ensure_layout(&c);
    const RectF handle = scrollbar_handle();
    if (!handle.empty() && nuski::ui::contains(handle, e.x, e.y)) {
        scrollbar_dragging_ = true;
        scrollbar_grab_y_ = e.y - handle.y;
        return true;
    }
    return handle_pointer_click(e, c);
}

bool MarkdownVisualView::onMove(const PointerMoveEvent& e, UiContext&) {
    if (scrollbar_dragging_) {
        const RectF vp = viewport_rect();
        const RectF handle = scrollbar_handle();
        const float track = std::max(1.f, vp.height - handle.height);
        const float ratio = std::clamp((e.y - scrollbar_grab_y_ - vp.y) / track, 0.f, 1.f);
        scroll_y_ = ratio * max_scroll();
        position_inline_editor();
        return true;
    }
    update_hover_targets(e.x, e.y);
    return false;
}

void MarkdownVisualView::onCancel() {
    scrollbar_dragging_ = false;
    Widget::onCancel();
}

bool MarkdownVisualView::onScroll(const ScrollEvent& e, UiContext&) {
    if (!std::isfinite(e.deltaY) || max_scroll() <= 0.f) return false;
    const float next = std::clamp(scroll_y_ + e.deltaY, 0.f, max_scroll());
    if (next == scroll_y_) return false;
    scroll_y_ = next;
    position_inline_editor();
    return true;
}

bool MarkdownVisualView::canConsumeScroll(float, float dy) const {
    if (dy > 0.f) return scroll_y_ < max_scroll();
    if (dy < 0.f) return scroll_y_ > 0.f;
    return false;
}

bool MarkdownVisualView::handle_shortcut_key(const KeyEvent& e, UiContext& c) {
    if (!has_primary_modifier(e.mods)) return false;
    if (e.key == Key::V && c.window != nullptr && paste_image_handler_) {
        const auto img = c.window->clipboardImage();
        if (img && paste_image_handler_(*img)) return true;
    }
    if (is_undo_shortcut(e) && undo_handler_) return undo_handler_();
    if (is_redo_shortcut(e) && redo_handler_) return redo_handler_();
    return false;
}

bool MarkdownVisualView::handle_scroll_key(const KeyEvent& e) {
    const float page = std::max(40.f, viewport_rect().height * 0.85f);
    if (e.key == Key::PageDown) {
        scroll_y_ = std::clamp(scroll_y_ + page, 0.f, max_scroll());
        return true;
    }
    if (e.key == Key::PageUp) {
        scroll_y_ = std::clamp(scroll_y_ - page, 0.f, max_scroll());
        return true;
    }
    if (e.key == Key::Home) {
        scroll_y_ = 0.f;
        return true;
    }
    if (e.key == Key::End) {
        scroll_y_ = max_scroll();
        return true;
    }
    return false;
}

bool MarkdownVisualView::onKey(const KeyEvent& e, UiContext& c) {
    return handle_shortcut_key(e, c) || handle_scroll_key(e);
}

RectF MarkdownVisualView::viewport_rect() const noexcept {
    const float reserve = max_scroll() > 0.f ? kScrollbarWidth : 0.f;
    return {bounds.x + 1.f, bounds.y + 1.f,
            std::max(0.f, bounds.width - 2.f - reserve),
            std::max(0.f, bounds.height - 2.f)};
}

RectF MarkdownVisualView::scrollbar_handle() const noexcept {
    const float maxS = max_scroll();
    if (maxS <= 0.f || bounds.height <= 4.f) return {};
    const float trackY = bounds.y + 2.f;
    const float trackH = bounds.height - 4.f;
    const float totalH = std::max(trackH, content_height_);
    const float handleH = std::min(trackH, std::max((trackH / totalH) * trackH, 24.f));
    const float y = trackY + (scroll_y_ / maxS) * (trackH - handleH);
    return {bounds.right() - kScrollbarWidth + 2.f, y, kScrollbarWidth - 4.f, handleH};
}

float MarkdownVisualView::max_scroll() const noexcept {
    const float availH = std::max(0.f, bounds.height - 2.f);
    return std::max(0.f, content_height_ - availH);
}

void MarkdownVisualView::clamp_scroll() noexcept {
    scroll_y_ = std::clamp(scroll_y_, 0.f, max_scroll());
}

void MarkdownVisualView::scroll_into_view(float contentY, float height) noexcept {
    const float vpH = std::max(0.f, bounds.height - 2.f);
    if (vpH <= 0.f) return;
    if (contentY < scroll_y_) scroll_y_ = contentY;
    else if (contentY + height > scroll_y_ + vpH) scroll_y_ = contentY + height - vpH;
    clamp_scroll();
}

void MarkdownVisualView::invalidate_layout() noexcept {
    layout_dirty_ = true;
}

void MarkdownVisualView::ensure_layout(UiContext* ctx) {
    const float contentW = std::max(40.f, bounds.width - 2.f - kScrollbarWidth - 2.f * kCanvasPadX);
    const float scale = ctx != nullptr ? ctx->scale : 1.f;
    const std::uint64_t fontRev = ctx != nullptr ? ctx->glyphs.fonts.revision() : 0u;
    const std::uint64_t monoFontRev = ctx != nullptr ? ctx->fontCollection(true).revision() : 0u;
    const bool needsRebuild = layout_dirty_ || std::abs(contentW - last_layout_width_) > 0.5f ||
                              std::abs(scale - last_layout_scale_) > 0.001f || fontRev != last_font_rev_ ||
                              monoFontRev != last_mono_font_rev_;
    if (!needsRebuild) return;
    rebuild_layout(contentW, ctx);
    last_layout_width_ = contentW;
    last_layout_scale_ = scale;
    last_font_rev_ = fontRev;
    last_mono_font_rev_ = monoFontRev;
    layout_dirty_ = false;
}

void MarkdownVisualView::rebuild_layout(float contentWidth, UiContext* ctx) {
    layouts_.clear();
    link_hits_.clear();
    banner_height_ = visual_supported_ ? 0.f : 38.f;
    float y = kCanvasPadY + banner_height_;
    for (std::size_t i = 0; i < model_.blocks.size(); ++i) {
        layout_block(i, contentWidth, y, ctx);
        y += kBlockGap;
    }
    content_height_ = y + kCanvasPadY + 48.f;
    rebuild_find_matches();
}

void MarkdownVisualView::layout_block(std::size_t idx, float contentWidth, float& y, UiContext* ctx) {
    const MdBlock& block = model_.blocks[idx];
    BlockLayout layout;
    layout.blockIndex = idx;
    layout.kind = block.kind;
    const float startY = y;

    switch (block.kind) {
    case MdBlockKind::Heading: {
        layout.headingLevel = block.level;
        const float size = heading_font_size(block.level);
        layout_runs(block.runs, kCanvasPadX, contentWidth, size, true, false, y, layout.tokens, ctx);
        if (block.level <= 2) y += 6.f;
        break;
    }
    case MdBlockKind::Paragraph:
        layout_runs(block.runs, kCanvasPadX, contentWidth, kBodyFontSize, false, false, y, layout.tokens, ctx);
        break;
    case MdBlockKind::BlockQuote: {
        y += kQuotePadY;
        const float innerW = std::max(40.f, contentWidth - kQuotePadLeft - 8.f);
        layout_runs(block.runs, kCanvasPadX + kQuotePadLeft, innerW, kBodyFontSize, false, true, y,
                    layout.tokens, ctx);
        y += kQuotePadY;
        break;
    }
    case MdBlockKind::BulletItem:
    case MdBlockKind::OrderedItem: {
        layout.prefixLabel = block.kind == MdBlockKind::BulletItem
                                 ? "\xe2\x80\xa2"
                                 : std::to_string(block.number) + ".";
        layout.prefixRect = {kCanvasPadX, y, kListIndent - 4.f, line_height_for(kBodyFontSize)};
        layout_runs(block.runs, kCanvasPadX + kListIndent, std::max(40.f, contentWidth - kListIndent),
                    kBodyFontSize, false, false, y, layout.tokens, ctx);
        break;
    }
    case MdBlockKind::TaskItem: {
        const float lh = line_height_for(kBodyFontSize);
        const float cbY = y + std::max(0.f, (lh - kCheckboxSize) * 0.5f);
        layout.checkbox = CheckboxHit{{kCanvasPadX, cbY, kCheckboxSize, kCheckboxSize},
                                      block.checkboxByte, block.checked};
        layout_runs(block.runs, kCanvasPadX + kListIndent, std::max(40.f, contentWidth - kListIndent),
                    kBodyFontSize, false, false, y, layout.tokens, ctx);
        y = std::max(y, startY + kCheckboxSize + 2.f);
        break;
    }
    case MdBlockKind::CodeFence:
        layout_code_fence(block, layout, contentWidth, y);
        break;
    case MdBlockKind::Table:
        layout_table(block, layout, contentWidth, y, ctx);
        break;
    case MdBlockKind::HorizontalRule:
        y += 14.f;
        break;
    case MdBlockKind::ImageBlock:
        layout_image_block(block, layout, contentWidth, y);
        break;
    }

    layout.rect = {kCanvasPadX, startY, contentWidth, std::max(22.f, y - startY)};
    layouts_.push_back(std::move(layout));
}

void MarkdownVisualView::layout_image_run(const MdInlineRun& run, float startX, float maxWidth,
                                          float maxRight, float fontSize, float lineH, float& x,
                                          float& y, float& rowH, std::vector<LaidOutToken>& out) {
    const auto& cached = resolve_local_image(run.url);
    const SizeF sz = cached.image
                         ? fit_image_size(cached.image->width, cached.image->height,
                                          maxWidth, kMaxInlineImageHeight)
                         : SizeF{std::min(maxWidth, 180.f), lineH + 4.f};
    if (x > startX && x + sz.width > maxRight) {
        x = startX;
        y += rowH;
        rowH = lineH;
    }
    out.push_back({{x, y, sz.width, sz.height}, {}, run.style, fontSize, false, false, false,
                   run.url, run.alt});
    x += sz.width + 4.f;
    rowH = std::max(rowH, sz.height + 4.f);
}

void MarkdownVisualView::layout_text_run(const MdInlineRun& run, float startX, float maxRight,
                                         float fontSize, float lineH, bool heading,
                                         bool preserveNewlines, float& x, float& y, float& rowH,
                                         std::vector<LaidOutToken>& out, UiContext* ctx) {
    const std::string_view slice = safe_slice(model_.source, run.srcStart, run.srcEnd);
    const bool isCode = run.has(MdStyle::Code);
    const bool isBold = heading || run.has(MdStyle::Bold);
    const bool isItalic = run.has(MdStyle::Italic);
    const float tokFont = isCode ? std::max(12.f, fontSize - 1.f) : fontSize;
    const float pad = isCode ? 8.f : 0.f;
    const bool isLink = run.has(MdStyle::Link) && !run.url.empty();
    for (const auto& piece : run_pieces(slice, isCode, preserveNewlines)) {
        if (piece == "\n") {
            x = startX;
            y += rowH;
            rowH = lineH;
            continue;
        }
        if (piece == " " && x == startX) continue;
        const float w = measure_styled_width(ctx, piece, tokFont, isBold, isItalic, isCode) + pad;
        if (should_wrap_piece(x, startX, w, maxRight, piece)) {
            x = startX;
            y += rowH;
            rowH = lineH;
        }
        const RectF rect{x, y, w, lineH};
        out.push_back({rect, piece, run.style, tokFont, isBold, isItalic, isCode, run.url, {}});
        if (isLink) link_hits_.push_back({rect, run.url});
        x += w;
    }
}

void MarkdownVisualView::layout_runs(const std::vector<MdInlineRun>& runs, float startX, float maxWidth,
                                     float fontSize, bool heading, bool preserveNewlines, float& y,
                                     std::vector<LaidOutToken>& out, UiContext* ctx) {
    const float lineH = line_height_for(fontSize);
    float x = startX;
    float rowH = lineH;
    const float maxRight = startX + std::max(20.f, maxWidth);
    for (const auto& run : runs) {
        if (run.has(MdStyle::Image)) {
            layout_image_run(run, startX, maxWidth, maxRight, fontSize, lineH, x, y, rowH, out);
        } else {
            layout_text_run(run, startX, maxRight, fontSize, lineH, heading, preserveNewlines,
                            x, y, rowH, out, ctx);
        }
    }
    y += rowH;
}

void MarkdownVisualView::layout_code_fence(const MdBlock& block, BlockLayout& layout,
                                           float, float& y) {
    const std::string_view code = safe_slice(model_.source, block.codeStart, block.codeEnd);
    layout.codeLines = split_code_lines(code);
    const float headerH = block.language.empty() ? 0.f : 18.f;
    const float lineH = line_height_for(kCodeFontSize);
    y += kCodePadY * 2.f + headerH + static_cast<float>(layout.codeLines.size()) * lineH;
}

MarkdownVisualView::TableRowLayout MarkdownVisualView::layout_table_row(
    const std::vector<MdTableCell>& cells, std::size_t cols, float colW, bool isHeader,
    float& y, UiContext* ctx) {
    TableRowLayout rowLayout;
    rowLayout.isHeader = isHeader;
    const float rowY = y;
    float maxRowH = line_height_for(kBodyFontSize) + kTableCellPadY * 2.f;
    for (std::size_t col = 0; col < cols; ++col) {
        TableCellLayout cellLayout;
        float cellY = rowY + kTableCellPadY;
        const float cellX = kCanvasPadX + static_cast<float>(col) * colW;
        if (col < cells.size()) {
            layout_runs(cells[col].runs, cellX + kTableCellPadX,
                        std::max(24.f, colW - 2.f * kTableCellPadX),
                        kBodyFontSize, isHeader, false, cellY, cellLayout.tokens, ctx);
        }
        maxRowH = std::max(maxRowH, (cellY - rowY) + kTableCellPadY);
        cellLayout.rect = {cellX, rowY, colW, maxRowH};
        rowLayout.cells.push_back(std::move(cellLayout));
    }
    for (auto& cell : rowLayout.cells) cell.rect.height = maxRowH;
    rowLayout.rect = {kCanvasPadX, rowY, colW * static_cast<float>(cols), maxRowH};
    y += maxRowH;
    return rowLayout;
}

void MarkdownVisualView::layout_table(const MdBlock& block, BlockLayout& layout, float contentWidth,
                                      float& y, UiContext* ctx) {
    std::size_t cols = block.headers.size();
    for (const auto& row : block.rows) cols = std::max(cols, row.size());
    if (cols == 0) {
        y += 24.f;
        return;
    }
    const float colW = std::max(48.f, contentWidth / static_cast<float>(cols));
    layout.tableRows.push_back(layout_table_row(block.headers, cols, colW, true, y, ctx));
    for (const auto& row : block.rows) {
        layout.tableRows.push_back(layout_table_row(row, cols, colW, false, y, ctx));
    }
}

void MarkdownVisualView::layout_image_block(const MdBlock& block, BlockLayout& layout,
                                            float contentWidth, float& y) {
    const auto& cached = resolve_local_image(block.target);
    const SizeF sz = cached.image
                         ? fit_image_size(cached.image->width, cached.image->height,
                                          contentWidth, kMaxInlineImageHeight)
                         : SizeF{std::min(contentWidth, 260.f), 36.f};
    layout.image = ImagePlacement{{kCanvasPadX, y, sz.width, sz.height}, block.target, block.alt};
    y += sz.height + 4.f;
}

void MarkdownVisualView::rebuild_find_matches() {
    find_matches_.clear();
    if (find_query_.empty()) return;
    const std::string needle = to_ascii_lower(find_query_);
    for (std::size_t i = 0; i < layouts_.size(); ++i) {
        const auto& layout = layouts_[i];
        if (layout.blockIndex >= model_.blocks.size()) continue;
        const auto& block = model_.blocks[layout.blockIndex];
        const std::string_view slice = safe_slice(model_.source, block.srcStart, block.srcEnd);
        if (contains_case_insensitive(slice, needle)) {
            find_matches_.push_back({i, layout.rect.y, layout.rect.height});
        }
    }
    if (active_find_index_ >= find_matches_.size()) active_find_index_ = 0;
}

const MarkdownVisualView::CachedImage& MarkdownVisualView::resolve_local_image(
    const std::string& target) {
    auto& entry = image_cache_[target];
    if (entry.attempted) return entry;
    entry.attempted = true;
    const auto path = resolve_safe_local_image(task_directory_, target);
    if (!path) return entry;
    entry.cacheKey = "tbimg:" + path->generic_string();
    entry.image = decode_image_file(*path);
    return entry;
}

void MarkdownVisualView::paint_banner(Painter& p, UiContext& c) const {
    const RectF vp = viewport_rect();
    const RectF banner{vp.x + kCanvasPadX, vp.y - scroll_y_ + kCanvasPadY,
                       std::max(0.f, vp.width - 2.f * kCanvasPadX), 30.f};
    const Color bg = nuski::blend(with_alpha(c.theme.warning, 42), c.theme.surface);
    c.fill(p, banner, bg, 6.f);
    c.outline(p, banner, c.theme.warning, 6.f);
    const std::string_view msg = validation_message_.empty()
                                     ? "Visual editing is disabled for this document; use Source mode."
                                     : std::string_view(validation_message_);
    c.text(p, nuski::ui::inset(banner, 10.f, kBannerPadY * 0.5f), msg, c.theme.text, 13.f, false, true);
}

void MarkdownVisualView::paint_block(Painter& p, UiContext& c, const BlockLayout& layout) {
    const RectF vp = viewport_rect();
    const float offsetY = vp.y - scroll_y_;
    const RectF box{vp.x + layout.rect.x, offsetY + layout.rect.y, layout.rect.width, layout.rect.height};

    switch (layout.kind) {
    case MdBlockKind::Heading:
        paint_tokens(p, c, layout.tokens, offsetY);
        if (layout.headingLevel <= 2) {
            c.fill(p, {box.x, box.bottom() - 2.f, box.width, 1.f}, c.theme.divider);
        }
        break;
    case MdBlockKind::Paragraph:
        paint_tokens(p, c, layout.tokens, offsetY);
        break;
    case MdBlockKind::BlockQuote: {
        const Color tint = nuski::blend(with_alpha(c.theme.accent, 22), c.theme.surfaceSunken);
        c.fill(p, box, tint, 4.f);
        c.fill(p, {box.x, box.y, 4.f, box.height}, c.theme.accent, 2.f);
        paint_tokens(p, c, layout.tokens, offsetY);
        break;
    }
    case MdBlockKind::BulletItem:
    case MdBlockKind::OrderedItem: {
        const RectF pref{vp.x + layout.prefixRect.x, offsetY + layout.prefixRect.y,
                         layout.prefixRect.width, layout.prefixRect.height};
        c.text(p, pref, layout.prefixLabel, c.theme.textSecondary, kBodyFontSize, false, false);
        paint_tokens(p, c, layout.tokens, offsetY);
        break;
    }
    case MdBlockKind::TaskItem:
        if (layout.checkbox) paint_checkbox(p, c, *layout.checkbox, offsetY);
        paint_tokens(p, c, layout.tokens, offsetY);
        break;
    case MdBlockKind::CodeFence:
        paint_code_fence(p, c, layout, offsetY);
        break;
    case MdBlockKind::Table:
        paint_table(p, c, layout, offsetY);
        break;
    case MdBlockKind::HorizontalRule:
        c.fill(p, {box.x, box.y + box.height * 0.5f, box.width, 1.f}, c.theme.divider);
        break;
    case MdBlockKind::ImageBlock:
        if (layout.image) {
            const RectF dst{vp.x + layout.image->rect.x, offsetY + layout.image->rect.y,
                            layout.image->rect.width, layout.image->rect.height};
            paint_image_rect(p, c, layout.image->target, layout.image->alt, dst);
        }
        break;
    }
}

void MarkdownVisualView::paint_tokens(Painter& p, UiContext& c,
                                      const std::vector<LaidOutToken>& tokens, float offsetY) {
    const float baseX = viewport_rect().x;
    for (const auto& tok : tokens) {
        const RectF screen{baseX + tok.rect.x, offsetY + tok.rect.y, tok.rect.width, tok.rect.height};
        paint_token(p, c, tok, screen);
    }
}

void MarkdownVisualView::paint_token(Painter& p, UiContext& c, const LaidOutToken& tok,
                                     RectF screenRect) {
    if (has_style(tok.style, MdStyle::Image)) {
        paint_image_rect(p, c, tok.url, tok.alt, screenRect);
        return;
    }
    const bool isLink = has_style(tok.style, MdStyle::Link);
    const bool isStrike = has_style(tok.style, MdStyle::Strike);
    const bool isCode = tok.monospace;

    RectF textRect = screenRect;
    if (isCode) {
        c.fill(p, screenRect, c.theme.surfaceSunken, 4.f);
        c.outline(p, screenRect, c.theme.border, 4.f);
        textRect = nuski::ui::inset(screenRect, 4.f, 0.f);
    }

    paint_find_match_in_text(p, c, tok.text, textRect, tok.fontSize, tok.bold, tok.italic, isCode);

    Color fg = c.theme.text;
    if (isLink) fg = (!hovered_link_.empty() && hovered_link_ == tok.url) ? c.theme.linkHover : c.theme.link;
    else if (isStrike) fg = c.theme.textMuted;

    draw_styled_text(p, c, textRect, tok.text, fg, tok.fontSize, tok.bold, tok.italic, isCode);
    if (isLink) {
        c.fill(p, {textRect.x, textRect.bottom() - 2.f, textRect.width, 1.f}, fg);
    }
    if (isStrike) {
        c.fill(p, {textRect.x, textRect.y + textRect.height * 0.52f, textRect.width, 1.f}, fg);
    }
}

void MarkdownVisualView::paint_code_fence(Painter& p, UiContext& c, const BlockLayout& layout,
                                          float offsetY) {
    const float baseX = viewport_rect().x;
    const RectF card{baseX + layout.rect.x, offsetY + layout.rect.y,
                     layout.rect.width, layout.rect.height};
    c.fill(p, card, c.theme.surfaceSunken, 6.f);
    c.outline(p, card, c.theme.border, 6.f);

    if (layout.blockIndex >= model_.blocks.size()) return;
    const MdBlock& block = model_.blocks[layout.blockIndex];
    float lineY = card.y + kCodePadY;
    if (!block.language.empty()) {
        c.text(p, {card.x + kCodePadX, lineY, std::max(0.f, card.width - 2.f * kCodePadX), 16.f},
               block.language, c.theme.textMuted, 11.f, false, true);
        lineY += 18.f;
    }
    const float lineH = line_height_for(kCodeFontSize);
    const float textW = std::max(0.f, card.width - 2.f * kCodePadX);
    for (const auto& line : layout.codeLines) {
        const RectF row{card.x + kCodePadX, lineY, textW, lineH};
        paint_find_match_in_text(p, c, line, row, kCodeFontSize, false, false, true);
        draw_styled_text(p, c, row, line, c.theme.text, kCodeFontSize, false, false, true);
        lineY += lineH;
    }
}

void MarkdownVisualView::paint_table(Painter& p, UiContext& c, const BlockLayout& layout,
                                     float offsetY) {
    const float baseX = viewport_rect().x;
    for (const auto& row : layout.tableRows) {
        const RectF rowRect{baseX + row.rect.x, offsetY + row.rect.y, row.rect.width, row.rect.height};
        if (row.isHeader) {
            c.fill(p, rowRect, c.theme.surfaceRaised, 3.f);
        }
        for (const auto& cell : row.cells) {
            const RectF cellRect{baseX + cell.rect.x, offsetY + cell.rect.y,
                                 cell.rect.width, cell.rect.height};
            c.outline(p, cellRect, c.theme.border);
            paint_tokens(p, c, cell.tokens, offsetY);
        }
    }
}

void MarkdownVisualView::paint_image_rect(Painter& p, UiContext& c, const std::string& target,
                                          const std::string& alt, RectF screenRect) {
    const auto& cached = resolve_local_image(target);
    if (cached.image) {
        if (const auto region = c.sprites.get(cached.cacheKey, *cached.image)) {
            p.drawSprite(c.physical(screenRect), *region, {255, 255, 255, 255}, nuski::gfx::Bilinear);
            c.outline(p, screenRect, c.theme.border, 4.f);
            return;
        }
    }
    c.fill(p, screenRect, c.theme.surfaceSunken, 4.f);
    c.outline(p, screenRect, c.theme.border, 4.f);
    const std::string label = alt.empty() ? ("[image: " + target + "]") : ("[image: " + alt + "]");
    c.text(p, nuski::ui::inset(screenRect, 8.f, 0.f), label, c.theme.textMuted, 13.f, false, true);
}

void MarkdownVisualView::paint_checkbox(Painter& p, UiContext& c, const CheckboxHit& hit,
                                        float offsetY) const {
    const RectF box{viewport_rect().x + hit.rect.x, offsetY + hit.rect.y,
                    hit.rect.width, hit.rect.height};
    c.fill(p, box, hit.checked ? c.theme.accent : c.theme.surfaceSunken, 4.f);
    c.outline(p, box, hit.checked ? c.theme.accent : c.theme.borderStrong, 4.f);
    if (hit.checked) draw_checkmark(p, c, box, c.theme.onAccent);
}

void MarkdownVisualView::paint_find_match_in_text(Painter& p, UiContext& c, const std::string& text,
                                                  RectF rect, float fontSize, bool bold, bool italic,
                                                  bool monospace) const {
    if (find_query_.empty() || text.empty()) return;
    const std::string lowerText = to_ascii_lower(text);
    const std::string lowerNeedle = to_ascii_lower(find_query_);
    const std::size_t pos = lowerText.find(lowerNeedle);
    if (pos == std::string::npos) return;
    const float preW = measure_styled_width(&c, std::string_view(text).substr(0, pos),
                                            fontSize, bold, italic, monospace);
    const float matchW = measure_styled_width(&c, std::string_view(text).substr(pos, lowerNeedle.size()),
                                              fontSize, bold, italic, monospace);
    const Color hl = nuski::blend(with_alpha(c.theme.warning, 96), c.theme.surface);
    c.fill(p, {rect.x + preW, rect.y + 1.f, std::min(matchW, std::max(0.f, rect.width - preW)),
               std::max(0.f, rect.height - 2.f)},
           hl, 3.f);
}

void MarkdownVisualView::begin_edit_block(
    std::size_t blockIndex, UiContext* ctx,
    std::optional<std::pair<std::size_t, std::size_t>> relSel) {
    if (!editable_ || !visual_supported_ || blockIndex >= model_.blocks.size() ||
        inline_editor_ == nullptr) {
        return;
    }
    if (editing_active_) commit_active_edit();
    if (blockIndex >= model_.blocks.size()) return;
    const MdBlock& block = model_.blocks[blockIndex];
    editing_active_ = true;
    editing_append_ = false;
    editing_block_index_ = blockIndex;
    edit_src_start_ = block.srcStart;
    edit_src_end_ = block.srcEnd;
    inline_editor_->readOnly = false;
    const auto slice = safe_slice(model_.source, edit_src_start_, edit_src_end_);
    inline_editor_->setText(std::string(slice));
    if (relSel) {
        inline_editor_->select(markdown_text::editor_offset(slice, relSel->first),
                               markdown_text::editor_offset(slice, relSel->second));
    }
    inline_editor_->visible = true;
    position_inline_editor();
    if (ctx != nullptr) ctx->focus(inline_editor_);
}

void MarkdownVisualView::begin_append_edit(UiContext* ctx) {
    if (!editable_ || !visual_supported_ || inline_editor_ == nullptr) return;
    if (editing_active_) commit_active_edit();
    editing_active_ = true;
    editing_append_ = true;
    editing_block_index_ = std::string::npos;
    edit_src_start_ = model_.source.size();
    edit_src_end_ = model_.source.size();
    inline_editor_->readOnly = false;
    inline_editor_->setText({});
    inline_editor_->visible = true;
    position_inline_editor();
    if (ctx != nullptr) ctx->focus(inline_editor_);
}

void MarkdownVisualView::position_inline_editor() {
    if (!editing_active_ || inline_editor_ == nullptr) return;
    const RectF vp = viewport_rect();
    const float offsetY = vp.y - scroll_y_;
    RectF target{vp.x + kCanvasPadX, offsetY + banner_height_ + kCanvasPadY,
                 std::max(80.f, vp.width - 2.f * kCanvasPadX), 72.f};
    if (!editing_append_ && editing_block_index_ < layouts_.size()) {
        const auto& layout = layouts_[editing_block_index_];
        target = {vp.x + layout.rect.x, offsetY + layout.rect.y,
                  layout.rect.width, std::max(layout.rect.height + 12.f, 44.f)};
    } else if (!layouts_.empty()) {
        const auto& last = layouts_.back();
        target.y = offsetY + last.rect.bottom() + kBlockGap;
    }
    inline_editor_->arrange(target);
}

const MarkdownVisualView::CheckboxHit* MarkdownVisualView::find_checkbox_at(
    float cx, float cy) const noexcept {
    const auto it = std::lower_bound(layouts_.begin(), layouts_.end(), cy,
        [](const BlockLayout& layout, float y) { return layout.rect.bottom() < y; });
    if (it != layouts_.end() && it->checkbox && nuski::ui::contains(it->checkbox->rect, cx, cy)) {
        return &*it->checkbox;
    }
    return nullptr;
}

const MarkdownVisualView::LinkHit* MarkdownVisualView::find_link_at(
    float cx, float cy) const noexcept {
    for (const auto& link : link_hits_) {
        if (nuski::ui::contains(link.rect, cx, cy)) return &link;
    }
    return nullptr;
}

std::optional<std::size_t> MarkdownVisualView::find_block_at(float cx, float cy) const noexcept {
    for (const auto& layout : layouts_) {
        if (nuski::ui::contains(layout.rect, cx, cy)) return layout.blockIndex;
    }
    return std::nullopt;
}

void MarkdownVisualView::update_hover_targets(float x, float y) {
    hovered_link_.clear();
    hovering_checkbox_ = false;
    hovering_editable_block_ = false;
    const RectF vp = viewport_rect();
    if (!nuski::ui::contains(vp, x, y)) return;
    const float cx = x - vp.x;
    const float cy = y - vp.y + scroll_y_;
    if (find_checkbox_at(cx, cy) != nullptr) {
        hovering_checkbox_ = true;
        return;
    }
    if (const auto* link = find_link_at(cx, cy)) {
        hovered_link_ = link->url;
        return;
    }
    if (editable_ && visual_supported_ && cy >= banner_height_) hovering_editable_block_ = true;
}

bool MarkdownVisualView::handle_pointer_click(const PointerButtonEvent& e, UiContext& c) {
    const RectF vp = viewport_rect();
    if (!nuski::ui::contains(vp, e.x, e.y)) return false;
    const float cx = e.x - vp.x;
    const float cy = e.y - vp.y + scroll_y_;
    if (const auto* cb = find_checkbox_at(cx, cy)) {
        return toggle_checkbox_at_byte(cb->checkboxByte);
    }
    if (const auto* link = find_link_at(cx, cy)) {
        activate_link(link->url);
        return true;
    }
    if (!editable_ || !visual_supported_) return true;
    if (const auto blockIdx = find_block_at(cx, cy)) {
        begin_edit_block(*blockIdx, &c);
        return true;
    }
    const bool belowLast = layouts_.empty() || cy > layouts_.back().rect.y + layouts_.back().rect.height;
    if (cy >= banner_height_ && belowLast) begin_append_edit(&c);
    return true;
}

void MarkdownVisualView::activate_link(const std::string& url) {
    linkActivated.emit(url);
    if (link_interceptor_ && link_interceptor_(url)) return;
    if (is_safe_external_url(url)) {
        nuski::desktop::openExternal(url);
    }
}

}  // namespace todobench
