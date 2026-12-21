// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/markdown_editor.h"

#include "app/markdown_history_view.h"
#include "app/markdown_visual_view.h"
#include "app/todobench_embedded_icons.h"
#include "domain/markdown_validation.h"

#include <nuski/ui/controls.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/overlays.h>
#include <nuski/ui/text_controls.h>
#include <nuski/ui/ui_context.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <utility>

namespace todobench {
namespace {

using nuski::gfx::Image;
using nuski::ui::Align;
using nuski::ui::Button;
using nuski::ui::ButtonVariant;
using nuski::ui::Direction;
using nuski::ui::Divider;
using nuski::ui::FlexBox;
using nuski::ui::IconMask;
using nuski::ui::Label;
using nuski::ui::LineEdit;
using nuski::ui::ModalDialog;
using nuski::ui::OverlayStack;
using nuski::ui::SemanticRole;
using nuski::ui::StackBox;
using nuski::ui::TabBar;
using nuski::ui::TextEdit;
using nuski::ui::ToolButton;
using nuski::ui::UiContext;
using nuski::ui::Widget;
using nuski::window::FileDialogOptions;
using nuski::window::Key;
using nuski::window::KeyEvent;

bool has_primary_modifier(std::uint8_t mods) noexcept {
    return (mods & (nuski::window::ModCtrl | nuski::window::ModSuper)) != 0;
}

bool is_undo_key(const KeyEvent& e) noexcept {
    const bool shift = (e.mods & nuski::window::ModShift) != 0;
    return e.key == Key::Z && !shift;
}

bool is_redo_key(const KeyEvent& e) noexcept {
    const bool shift = (e.mods & nuski::window::ModShift) != 0;
    return (e.key == Key::Z && shift) || e.key == Key::Y;
}

IconMask::Provider make_lucide_provider(std::string_view iconName) {
    const auto svg = ::embedded_lucide_svg(iconName);
    if (!svg) return {};
    const std::string_view svgView = *svg;
    return [svgView](unsigned px) {
        return nuski::gfx::rasterizeSvgMask(svgView, px, px).value_or(nuski::gfx::MaskImage{});
    };
}

std::string trim_whitespace(std::string_view sv) {
    const auto first = sv.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = sv.find_last_not_of(" \t\r\n");
    return std::string(sv.substr(first, last - first + 1));
}

std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv) out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

std::optional<Image> decode_image_path(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    if (bytes.size() < 4) return std::nullopt;
    if (bytes[0] == 0x89u && bytes[1] == 0x50u && bytes[2] == 0x4Eu && bytes[3] == 0x47u) {
        return nuski::gfx::decodePng(bytes);
    }
    if (bytes[0] == 0xFFu && bytes[1] == 0xD8u && bytes[2] == 0xFFu) {
        return nuski::gfx::decodeJpeg(bytes);
    }
    return std::nullopt;
}

int tab_index_from_key(std::string_view key) noexcept {
    if (key == "source") return 1;
    if (key == "history") return 2;
    return 0;
}

}  // namespace

class MarkdownEditor::SourceTextEdit final : public TextEdit {
public:
    SourceTextEdit() {
        wordWrap = true;
        monospace = true;
        semanticId = "markdownSource";
        flexGrow = 1.f;
    }

    std::pair<std::size_t, std::size_t> canonical_selection(std::string_view source) const {
        const auto a = markdown_text::source_offset(source, anchor());
        const auto b = markdown_text::source_offset(source, cursor());
        return std::minmax(a, b);
    }

    std::function<bool(const Image&)> onPasteImage;
    std::function<bool()> onUndo;
    std::function<bool()> onRedo;

    bool onKey(const KeyEvent& e, UiContext& c) override {
        if (has_primary_modifier(e.mods)) {
            if (e.key == Key::V && try_paste_image(c)) return true;
            if (is_undo_key(e) && onUndo) return onUndo();
            if (is_redo_key(e) && onRedo) return onRedo();
        }
        return TextEdit::onKey(e, c);
    }

private:
    bool try_paste_image(UiContext& c) const {
        if (!onPasteImage || c.window == nullptr) return false;
        const auto img = c.window->clipboardImage();
        return img && onPasteImage(*img);
    }
};

MarkdownEditor::MarkdownEditor() : FlexBox(Direction::Column, 4.f, 0.f) {
    semanticId = "markdownEditor";
    flexGrow = 1.f;
    build_toolbar();
    build_tabs_and_views();
    build_find_bar();
    wire_signals();
    apply_editable_state();
}

MarkdownEditor::~MarkdownEditor() {
    detachLifetime();
    dialog_pool_.reset();
}

void MarkdownEditor::build_toolbar() {
    auto& bar = emplace<FlexBox>(Direction::Row, 2.f, 2.f);
    bar.role = SemanticRole::ToolBar;
    bar.semanticId = "markdownFormatting";
    bar.wrap = true;
    bar.align = Align::Center;
    bar.flexShrink = 0.f;
    toolbar_ = &bar;

    add_toolbar_button("H1", "Heading 1", "heading-1", [this] { insert_heading(1); });
    add_toolbar_button("H2", "Heading 2", "heading-2", [this] { insert_heading(2); });
    add_toolbar_button("H3", "Heading 3", "heading-3", [this] { insert_heading(3); });
    add_toolbar_separator();
    add_toolbar_button("B", "Bold", "bold", [this] { insert_bold(); });
    add_toolbar_button("I", "Italic", "italic", [this] { insert_italic(); });
    add_toolbar_button("S", "Strikethrough", "strikethrough", [this] { insert_strikethrough(); });
    add_toolbar_separator();
    add_toolbar_button("List", "Bulleted list", "list", [this] { insert_bullets(); });
    add_toolbar_button("1. List", "Numbered list", "list-ordered", [this] { insert_numbered(); });
    add_toolbar_button("Checklist", "Checklist", "list-checks", [this] { insert_checklist(); });
    add_toolbar_separator();
    add_toolbar_button("Quote", "Block quote", "quote", [this] { insert_quote(); });
    add_toolbar_button("Code", "Fenced code", "code", [this] { insert_code(); });
    add_toolbar_separator();
    add_toolbar_button("Link", "Insert link", "link", [this] { insert_link(); });
    add_toolbar_button("Image", "Insert image", "image", [this] { insert_image(); });
    add_toolbar_button("Table", "Insert table", "table", [this] { insert_table(); });
}

void MarkdownEditor::add_toolbar_button(std::string label, std::string tooltip,
                                        std::string_view icon, std::function<void()> callback) {
    auto& btn = toolbar_->emplace<ToolButton>(label, tooltip);
    btn.accessibleName = std::move(label);
    btn.tooltip = std::move(tooltip);
    btn.showTextBesideIcon = false;
    btn.preferred = {30.f, 28.f};
    btn.semanticId = "markdownFormatting/" + std::string(icon);
    if (auto provider = make_lucide_provider(icon)) {
        btn.setMaskProvider("lucide:" + std::string(icon), std::move(provider));
    }
    keep(btn.clicked.connect(std::move(callback)));
    toolbar_buttons_.push_back(&btn);
}

void MarkdownEditor::add_toolbar_separator() {
    auto& sep = toolbar_->emplace<Divider>();
    sep.preferred = {1.f, 22.f};
}

void MarkdownEditor::build_tabs_and_views() {
    auto& tabs = emplace<TabBar>();
    tabs.semanticId = "markdownTabs";
    tabs.flexShrink = 0.f;
    tabs.addTab("visual", "Visual");
    tabs.addTab("source", "Source");
    tabs.addTab("history", "History");
    tabs.select(0);
    tabs_ = &tabs;

    auto& stack = emplace<StackBox>();
    stack.semanticId = "markdownStack";
    stack.flexGrow = 1.f;
    stack.active = 0;
    stack_ = &stack;

    visual_ = &stack.emplace<MarkdownVisualView>();
    source_ = &stack.emplace<SourceTextEdit>();
    history_ = &stack.emplace<MarkdownHistoryView>();
}

void MarkdownEditor::build_find_bar() {
    auto& bar = emplace<FlexBox>(Direction::Row, 6.f, 4.f);
    bar.semanticId = "markdownFindBar";
    bar.align = Align::Center;
    bar.flexShrink = 0.f;
    bar.visible = false;
    find_bar_ = &bar;

    auto& input = bar.emplace<LineEdit>();
    input.semanticId = "markdownFindInput";
    input.placeholder = "Find in notes...";
    input.clearable = true;
    input.flexGrow = 1.f;
    find_input_ = &input;

    auto& status = bar.emplace<Label>("", 12.f, true);
    status.flexShrink = 0.f;
    find_status_ = &status;

    auto& prev = bar.emplace<Button>("Prev", ButtonVariant::Ghost);
    prev.semanticId = "markdownFindPrev";
    prev.flexShrink = 0.f;
    find_prev_btn_ = &prev;

    auto& next = bar.emplace<Button>("Next", ButtonVariant::Ghost);
    next.semanticId = "markdownFindNext";
    next.flexShrink = 0.f;
    find_next_btn_ = &next;

    auto& close = bar.emplace<Button>("Close", ButtonVariant::Ghost);
    close.semanticId = "markdownFindClose";
    close.flexShrink = 0.f;
    find_close_btn_ = &close;
}

void MarkdownEditor::wire_signals() {
    keep(tabs_->changed.connect([this](const std::string& key) {
        on_tab_changed(tab_index_from_key(key));
    }));
    keep(source_->changed.connect([this](const std::string& text) {
        on_source_changed(text);
    }));
    keep(visual_->sourceChanged.connect([this](const std::string& text) {
        on_visual_source_changed(text);
    }));
    keep(visual_->linkActivated.connect([this](const std::string& url) {
        linkActivated.emit(url);
    }));

    visual_->set_paste_image_handler([this](const Image& img) { return paste_image(img); });
    visual_->set_undo_redo_handlers([this] { return perform_undo(); },
                                    [this] { return perform_redo(); });
    source_->onPasteImage = [this](const Image& img) { return paste_image(img); };
    source_->onUndo = [this] { return perform_undo(); };
    source_->onRedo = [this] { return perform_redo(); };

    keep(find_input_->changed.connect([this](const std::string& q) { apply_find_query(q, true); }));
    keep(find_input_->enterPressed.connect([this] { find_step(true); }));
    keep(find_input_->escapePressed.connect([this] { close_find_bar(); }));
    keep(find_prev_btn_->clicked.connect([this] { find_step(false); }));
    keep(find_next_btn_->clicked.connect([this] { find_step(true); }));
    keep(find_close_btn_->clicked.connect([this] { close_find_bar(); }));
}

void MarkdownEditor::set_markdown(const std::string& markdown) {
    updating_ = true;
    ++document_generation_;
    checkbox_edits_.clear();
    visual_->set_markdown(markdown);
    original_markdown_ = markdown;
    canonical_markdown_ = markdown;
    edited_since_load_ = false;
    undo_stack_.reset({canonical_markdown_, canonical_markdown_.size(), canonical_markdown_.size()});
    revalidate_visual();
    sync_views_from_canonical(true, false, true);
    apply_editable_state();
    updating_ = false;
    if (find_bar_->visible) apply_find_query(find_input_->text());
}

std::string MarkdownEditor::markdown() const {
    visual_->commit_active_edit();
    return canonical_markdown_;
}

bool MarkdownEditor::is_dirty() const {
    if (visual_->has_active_edit()) return visual_->effective_markdown() != original_markdown_;
    return edited_since_load_ && canonical_markdown_ != original_markdown_;
}

void MarkdownEditor::mark_clean() {
    if (visual_->has_active_edit()) visual_->commit_active_edit();
    original_markdown_ = canonical_markdown_;
    edited_since_load_ = false;
}

void MarkdownEditor::set_editable(bool editable) {
    editable_ = editable;
    apply_editable_state();
}

void MarkdownEditor::set_task_directory(const std::filesystem::path& directory) {
    task_directory_ = directory;
    visual_->set_task_directory(directory);
}

void MarkdownEditor::set_image_importer(std::function<std::string(const Image&)> importer) {
    image_importer_ = std::move(importer);
}

void MarkdownEditor::set_link_interceptor(std::function<bool(const std::string&)> interceptor) {
    visual_->set_link_interceptor(std::move(interceptor));
}

void MarkdownEditor::set_overlays(OverlayStack* overlays) {
    overlays_ = overlays != nullptr ? nuski::WeakRef<OverlayStack>(*overlays)
                                    : nuski::WeakRef<OverlayStack>{};
}

void MarkdownEditor::set_history(const std::vector<HistoryEntry>& entries) {
    history_->set_current_markdown(visual_->has_active_edit() ? visual_->effective_markdown() : canonical_markdown_);
    history_->set_entries(entries);
}

bool MarkdownEditor::has_note_focus() const {
    const auto* ctx = contextPtr();
    if (ctx == nullptr) return false;
    const Widget* focused = ctx->focused();
    if (focused == nullptr) return false;
    return visual_->has_focus_within(ctx) || focused->within(*source_) ||
           history_->has_focus_within(ctx);
}

void MarkdownEditor::find_in_notes() {
    find_bar_->visible = true;
    apply_find_query(find_input_->text(), true);
    if (auto* ctx = contextPtr()) ctx->focus(find_input_);
}

void MarkdownEditor::set_active_tab(int index) {
    if (index < 0 || index > 2) return;
    tabs_->select(static_cast<std::size_t>(index));
    if (active_tab_ != index) on_tab_changed(index);
}

int MarkdownEditor::active_tab() const {
    return active_tab_;
}

bool MarkdownEditor::paste_image(const Image& image) {
    if (!can_format() || !image_importer_) return false;
    if (image.width == 0 || image.height == 0 || image.pixels.empty()) return false;
    const std::string link = image_importer_(image);
    if (link.empty()) return false;
    apply_command([&link](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_image(md, s, e, link);
    });
    return true;
}

void MarkdownEditor::insert_bold() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::toggle_bold(md, s, e);
    });
}

void MarkdownEditor::insert_italic() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::toggle_italic(md, s, e);
    });
}

void MarkdownEditor::insert_strikethrough() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::toggle_strikethrough(md, s, e);
    });
}

void MarkdownEditor::insert_heading(int level) {
    const int clamped = std::clamp(level, 1, 6);
    apply_command([clamped](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_heading(md, s, e, clamped);
    });
}

void MarkdownEditor::insert_bullets() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_bullets(md, s, e);
    });
}

void MarkdownEditor::insert_numbered() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_numbered(md, s, e);
    });
}

void MarkdownEditor::insert_checklist() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_checklist(md, s, e);
    });
}

void MarkdownEditor::insert_quote() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_quote(md, s, e);
    });
}

void MarkdownEditor::insert_code() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_code(md, s, e);
    });
}

void MarkdownEditor::insert_link() {
    if (!can_format()) return;
    if (active_tab_ == 1) {
        apply_command([](std::string_view md, std::size_t s, std::size_t e) {
            return todobench::insert_link(md, s, e, "url");
        });
        return;
    }
    visual_->commit_active_edit();
    if (!can_format()) return;
    const bool wasEditing = visual_->has_edit_selection();
    const auto [selStart, selEnd] = visual_->canonical_selection();
    if (resolve_overlays() != nullptr && contextPtr() != nullptr) {
        open_link_dialog(selStart, selEnd, wasEditing);
        return;
    }
    apply_markdown_edit(todobench::insert_link(canonical_markdown_, selStart, selEnd, "https://"),
                        true, wasEditing);
}

void MarkdownEditor::insert_image() {
    if (!can_format()) return;
    if (active_tab_ == 1) {
        apply_command([](std::string_view md, std::size_t s, std::size_t e) {
            return todobench::insert_image(md, s, e, "assets/image.png");
        });
        return;
    }
    auto* ctx = contextPtr();
    if (ctx != nullptr && ctx->loop != nullptr && image_importer_) {
        if (!dialog_pool_) dialog_pool_ = std::make_unique<nuski::ThreadPool>(1);
        FileDialogOptions opts;
        opts.title = "Insert image";
        opts.initialDir = task_directory_.string();
        opts.filters = {{"Images", {"png", "jpg", "jpeg"}}};
        pending_dialog_ = nuski::window::openFileDialogAsync(
            *dialog_pool_, *ctx->loop, nuski::WeakRef<MarkdownEditor>(*this), std::move(opts),
            [generation = document_generation_](MarkdownEditor& self, std::vector<std::string> paths) {
                if (self.document_generation_ != generation || !self.can_format()) return;
                self.import_image_from_paths(paths);
            });
        return;
    }
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_image(md, s, e, "assets/image.png");
    });
}

void MarkdownEditor::insert_table() {
    apply_command([](std::string_view md, std::size_t s, std::size_t e) {
        return todobench::insert_table(md, s, e);
    });
}

bool MarkdownEditor::can_format() const noexcept {
    if (!editable_) return false;
    return active_tab_ == 1 || (active_tab_ == 0 && visual_supported_);
}

void MarkdownEditor::apply_editable_state() {
    const bool allowFormat = can_format();
    toolbar_->states.enabled = allowFormat;
    for (auto* btn : toolbar_buttons_) btn->states.enabled = allowFormat;
    source_->readOnly = !editable_;
    visual_->set_editable(editable_);
}

void MarkdownEditor::revalidate_visual() {
    const auto validation = validate_markdown_for_visual(canonical_markdown_);
    visual_supported_ = validation.supported;
    visual_->set_visual_supported(validation.supported, validation.message);
}

void MarkdownEditor::sync_views_from_canonical(bool updateSource, bool updateVisual,
                                               bool updateHistory) {
    if (updateSource && source_->text() != canonical_markdown_) {
        source_->setText(canonical_markdown_);
    }
    if (updateVisual && visual_->markdown() != canonical_markdown_) {
        visual_->set_markdown(canonical_markdown_);
    }
    if (updateHistory) {
        history_->set_current_markdown(canonical_markdown_);
    }
}

void MarkdownEditor::on_tab_changed(int index) {
    if (visual_->has_active_edit()) visual_->commit_active_edit();
    active_tab_ = std::clamp(index, 0, 2);
    stack_->active = static_cast<std::size_t>(active_tab_);
    updating_ = true;
    if (active_tab_ == 0) {
        revalidate_visual();
        sync_views_from_canonical(false, true, false);
    } else if (active_tab_ == 1) {
        sync_views_from_canonical(true, false, false);
    } else {
        sync_views_from_canonical(false, false, true);
    }
    apply_editable_state();
    updating_ = false;
    if (find_bar_->visible) apply_find_query(find_input_->text());
}

void MarkdownEditor::on_source_changed(const std::string& text) {
    if (updating_) return;
    edited_since_load_ = true;
    flush_checkbox_edits();
    canonical_markdown_ = markdown_text::restore_endings(text, canonical_markdown_, canonical_markdown_);
    const auto [selStart, selEnd] = source_->canonical_selection(canonical_markdown_);
    undo_stack_.push({canonical_markdown_, selStart, selEnd}, true);
    revalidate_visual();
    apply_editable_state();
    if (find_bar_->visible) apply_find_query(find_input_->text());
    edited.emit();
}

void MarkdownEditor::on_visual_source_changed(const std::string& text) {
    if (updating_) return;
    edited_since_load_ = true;
    if (const auto byte = visual_->changed_checkbox();
        byte && *byte < canonical_markdown_.size() && text.size() == canonical_markdown_.size()) {
        // A task marker cannot change validation or layout. Sync the hidden
        // source control when its tab is shown.
        if (checkbox_edits_.size() >= undo_depth) flush_checkbox_edits();
        checkbox_edits_.push_back({*byte, canonical_markdown_.at(*byte), text.at(*byte)});
        canonical_markdown_[*byte] = text[*byte];
        edited.emit();
        return;
    }
    flush_checkbox_edits();
    canonical_markdown_ = text;
    const auto [selStart, selEnd] = visual_->canonical_selection();
    undo_stack_.push({canonical_markdown_, selStart, selEnd}, false);
    updating_ = true;
    revalidate_visual();
    sync_views_from_canonical(true, false, false);
    apply_editable_state();
    updating_ = false;
    edited.emit();
}

// Keep toggles as one-byte deltas until the snapshot-based undo stack is needed.
void MarkdownEditor::flush_checkbox_edits() {
    if (checkbox_edits_.empty()) return;
    auto state = canonical_markdown_;
    for (auto it = checkbox_edits_.rbegin(); it != checkbox_edits_.rend(); ++it) {
        state[it->byte] = it->before;
    }
    for (const auto& change : checkbox_edits_) {
        state[change.byte] = change.after;
        undo_stack_.push({state, change.byte, change.byte});
    }
    checkbox_edits_.clear();
}

void MarkdownEditor::apply_command(
    const std::function<MarkdownEdit(std::string_view, std::size_t, std::size_t)>& fn) {
    if (!can_format()) return;
    std::size_t selStart = canonical_markdown_.size();
    std::size_t selEnd = canonical_markdown_.size();
    bool reopenVisual = false;
    if (active_tab_ == 1) {
        std::tie(selStart, selEnd) = source_->canonical_selection(canonical_markdown_);
    } else {
        visual_->commit_active_edit();
        if (!can_format()) return;
        reopenVisual = visual_->has_edit_selection();
        std::tie(selStart, selEnd) = visual_->canonical_selection();
    }
    const MarkdownEdit edit = fn(canonical_markdown_, selStart, selEnd);
    apply_markdown_edit(edit, true, reopenVisual);
}

void MarkdownEditor::apply_markdown_edit(const MarkdownEdit& edit, bool pushUndo,
                                         bool reopenVisual) {
    if (pushUndo) {
        flush_checkbox_edits();
        undo_stack_.push(edit, false);
    }
    edited_since_load_ = true;
    canonical_markdown_ = edit.newMarkdown;

    updating_ = true;
    revalidate_visual();
    sync_views_from_canonical(true, true, active_tab_ == 2);
    source_->select(markdown_text::editor_offset(canonical_markdown_, edit.newSelStart),
                    markdown_text::editor_offset(canonical_markdown_, edit.newSelEnd));
    if (active_tab_ == 0 && reopenVisual && visual_supported_) {
        visual_->focus_block_for_offset(edit.newSelStart, edit.newSelStart, edit.newSelEnd);
    }
    apply_editable_state();
    updating_ = false;
    if (find_bar_->visible) apply_find_query(find_input_->text());
    edited.emit();
}

bool MarkdownEditor::perform_undo() {
    if (!can_format()) return false;
    if (visual_->has_active_edit() && visual_->effective_markdown() != canonical_markdown_) {
        visual_->commit_active_edit();
    }
    flush_checkbox_edits();
    if (!undo_stack_.can_undo()) return false;
    const bool reopenVisual = active_tab_ == 0 && visual_->has_edit_selection();
    apply_markdown_edit(undo_stack_.undo(), false, reopenVisual);
    return true;
}

bool MarkdownEditor::perform_redo() {
    if (!can_format() || !checkbox_edits_.empty() || !undo_stack_.can_redo()) return false;
    if (visual_->has_active_edit() && visual_->effective_markdown() != canonical_markdown_) return false;
    const bool reopenVisual = active_tab_ == 0 && visual_->has_edit_selection();
    apply_markdown_edit(undo_stack_.redo(), false, reopenVisual);
    return true;
}

OverlayStack* MarkdownEditor::resolve_overlays() {
    OverlayStack* stack = nullptr;
    overlays_.invoke([&](OverlayStack& s) { stack = &s; });
    if (stack != nullptr) return stack;
    return OverlayStack::ancestor(*this);
}

void MarkdownEditor::open_link_dialog(std::size_t selStart, std::size_t selEnd, bool reopenVisual) {
    auto* stack = resolve_overlays();
    auto* ctx = contextPtr();
    if (stack == nullptr || ctx == nullptr) return;

    auto dialog = std::make_unique<ModalDialog>("Insert link");
    dialog->body.emplace<Label>("URL", 13.f, true);
    auto& urlEdit = dialog->body.emplace<LineEdit>("https://");
    urlEdit.semanticId = "markdownLinkUrlInput";
    auto& cancel = dialog->buttonBar.emplace<Button>("Cancel", ButtonVariant::Ghost);
    auto& ok = dialog->buttonBar.emplace<Button>("Insert", ButtonVariant::Primary);

    nuski::WeakRef<ModalDialog> dialogRef(*dialog);
    nuski::WeakRef<LineEdit> urlRef(urlEdit);
    dialog->keep(cancel.clicked.connect([dialogRef] {
        dialogRef.invoke([](ModalDialog& d) { d.reject(); });
    }));
    dialog->keep(ok.clicked.connect([dialogRef] {
        dialogRef.invoke([](ModalDialog& d) { d.accept(); });
    }));
    dialog->keep(urlEdit.enterPressed.connect([dialogRef] {
        dialogRef.invoke([](ModalDialog& d) { d.accept(); });
    }));
    dialog->keep(urlEdit.escapePressed.connect([dialogRef] {
        dialogRef.invoke([](ModalDialog& d) { d.reject(); });
    }));

    nuski::WeakRef<MarkdownEditor> self(*this);
    dialog->keep(dialog->finished.connect(
        [self, urlRef, selStart, selEnd, reopenVisual, generation = document_generation_](bool accepted) {
            if (!accepted) return;
            std::string url;
            urlRef.invoke([&](LineEdit& input) { url = trim_whitespace(input.text()); });
            if (url.empty()) return;
            self.invoke([&](MarkdownEditor& ed) {
                if (ed.document_generation_ != generation || !ed.can_format()) return;
                const std::string_view label = selStart == selEnd ? std::string_view(url)
                                                                  : std::string_view{};
                const auto edit = todobench::insert_link(ed.canonical_markdown_, selStart, selEnd,
                                                         url, label);
                ed.apply_markdown_edit(edit, true, reopenVisual);
            });
        }));

    dialog->initialFocus = nuski::WeakRef<nuski::ui::Widget>(urlEdit);
    stack->push(std::move(dialog), *ctx);
}

void MarkdownEditor::import_image_from_paths(const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    if (const auto decoded = decode_image_path(paths.front())) {
        paste_image(*decoded);
    }
}

void MarkdownEditor::apply_find_query(const std::string& query, bool selectMatch) {
    if (active_tab_ == 0) {
        visual_->set_find_query(query, selectMatch);
    } else if (active_tab_ == 1) {
        rebuild_source_find_matches();
        if (selectMatch) select_source_match();
        else source_find_index_ = std::string::npos;
    } else {
        history_->set_find_query(query);
    }
    update_find_status();
}

void MarkdownEditor::find_step(bool forward) {
    if (active_tab_ == 0) {
        if (forward) visual_->find_next();
        else visual_->find_prev();
    } else if (active_tab_ == 1) {
        if (!source_find_matches_.empty()) {
            const std::size_t n = source_find_matches_.size();
            if (source_find_index_ >= n) source_find_index_ = forward ? 0 : n - 1;
            else source_find_index_ = (source_find_index_ + (forward ? 1 : n - 1)) % n;
            select_source_match();
        }
    } else {
        if (forward) history_->find_next();
        else history_->find_prev();
    }
    update_find_status();
}

void MarkdownEditor::close_find_bar() {
    find_bar_->visible = false;
    visual_->set_find_query({});
    history_->set_find_query({});
    source_find_matches_.clear();
    if (auto* ctx = contextPtr()) {
        if (active_tab_ == 0) ctx->focus(visual_);
        else if (active_tab_ == 1) ctx->focus(source_);
        else ctx->focus(history_);
    }
}

void MarkdownEditor::update_find_status() {
    const std::string& query = find_input_->text();
    if (query.empty()) {
        find_status_->accessibleName.clear();
        return;
    }
    std::size_t count = 0;
    if (active_tab_ == 0) count = visual_->find_match_count();
    else if (active_tab_ == 1) count = source_find_matches_.size();
    else count = history_->find_match_count();
    find_status_->accessibleName = count == 0 ? "No matches"
                                              : std::to_string(count) + (count == 1 ? " match" : " matches");
}

void MarkdownEditor::rebuild_source_find_matches() {
    source_find_matches_.clear();
    source_find_index_ = 0;
    const std::string query = to_ascii_lower(find_input_->text());
    if (query.empty()) return;
    const std::string haystack = to_ascii_lower(source_->text());
    std::size_t pos = 0;
    while ((pos = haystack.find(query, pos)) != std::string::npos) {
        source_find_matches_.push_back(pos);
        pos += query.size();
    }
}

void MarkdownEditor::select_source_match() {
    if (source_find_matches_.empty()) return;
    const std::size_t start = source_find_matches_[source_find_index_];
    const std::size_t len = find_input_->text().size();
    const std::size_t limit = source_->text().size();
    source_->select(std::min(start, limit), std::min(start + len, limit));
}

}  // namespace todobench
