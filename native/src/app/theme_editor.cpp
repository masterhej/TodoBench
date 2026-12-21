// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/theme_editor.h"

#include "app/color_picker.h"
#include "app/icons.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <nuski/ui/controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/text_controls.h>
#include <string_view>
#include <utility>
#include <vector>

namespace todobench {
namespace {

struct ScopedSync {
    bool& flag;
    explicit ScopedSync(bool& target) noexcept : flag(target) { flag = true; }
    ~ScopedSync() { flag = false; }
    ScopedSync(const ScopedSync&) = delete;
    ScopedSync& operator=(const ScopedSync&) = delete;
};

struct ScopedTheme {
    nuski::ui::UiContext& ctx;
    nuski::ThemeTokens previous;

    ScopedTheme(nuski::ui::UiContext& target, const nuski::ThemeTokens& next) noexcept
        : ctx(target), previous(target.theme) {
        ctx.theme = next;
    }

    ~ScopedTheme() { ctx.theme = previous; }
    ScopedTheme(const ScopedTheme&) = delete;
    ScopedTheme& operator=(const ScopedTheme&) = delete;
};

constexpr std::array<PaletteRole, 11> kContrastPartners{{
    PaletteRole::Text,          // Window
    PaletteRole::Text,          // Surface
    PaletteRole::Text,          // Alternate
    PaletteRole::Surface,       // Text
    PaletteRole::Surface,       // Muted
    PaletteRole::ButtonText,    // Button
    PaletteRole::Button,        // ButtonText
    PaletteRole::SelectedText,  // Accent
    PaletteRole::Accent,        // SelectedText
    PaletteRole::Surface,       // Border
    PaletteRole::Surface,       // Link
}};

constexpr bool is_ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view trim_ascii(std::string_view text) noexcept {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && is_ascii_space(text[start])) ++start;
    while (end > start && is_ascii_space(text[end - 1])) --end;
    return text.substr(start, end - start);
}

std::string to_lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

std::size_t find_preset_index(const std::string& id) {
    const auto& presets = theme_presets();
    for (std::size_t i = 0; i < presets.size(); ++i) {
        if (presets[i].id == id) return i;
    }
    return 0;
}

nuski::Color contrast_partner_color(PaletteRole role, const AppPalette& palette) noexcept {
    const auto index = static_cast<std::size_t>(role);
    const auto partner = index < kContrastPartners.size() ? kContrastPartners[index] : PaletteRole::Surface;
    return palette.color(partner);
}

std::string format_contrast_feedback(double text_ratio, double selection_ratio) {
    char buffer[128];
    const int written = std::snprintf(
        buffer, sizeof(buffer),
        "Text contrast: %.1f:1 \xc2\xb7 Selection: %.1f:1",
        text_ratio, selection_ratio);
    std::string summary = written > 0
        ? std::string(buffer, static_cast<std::size_t>(std::min<int>(written, static_cast<int>(sizeof(buffer) - 1))))
        : std::string{};
    if (std::min(text_ratio, selection_ratio) < 4.5) {
        summary += " \xe2\x80\x94 Low contrast: consider changing text or background colors.";
    }
    return summary;
}

void draw_wrapped_preview_text(nuski::gfx::Painter& p,
                               nuski::ui::UiContext& c,
                               nuski::gfx::RectF box,
                               std::string_view text,
                               float font_size,
                               nuski::Color color) {
    const auto phys = c.physical(box);
    if (phys.empty()) return;
    const auto layout = c.wrapText(text, font_size, box.width);
    p.pushClip(phys);
    double y = phys.y;
    for (const auto& line : layout.lines) {
        if (y >= static_cast<double>(phys.bottom())) break;
        c.glyphs.draw(p, line.run, phys.x, static_cast<float>(y + line.ascent), font_size * c.scale, color);
        y += line.ascent + line.descent + std::max(0.0, line.lineGap);
    }
    p.popClip();
}

}  // namespace

class ThemeEditor::SwatchButton final : public nuski::ui::Button {
public:
    explicit SwatchButton(std::string caption)
        : Button(std::move(caption), nuski::ui::ButtonVariant::Tonal) {
        preferred = {32.f, 34.f};
        minSize = {32.f, 34.f};
        flexShrink = 0.f;
    }

    void set_color(nuski::Color color) {
        color_ = {color.r, color.g, color.b, 255};
        value = format_hex_color(color_);
    }

    nuski::gfx::SizeF measure(float, float) override {
        return sized({32.f, 34.f});
    }

    void paint(nuski::gfx::Painter& p, nuski::ui::UiContext& c) override {
        const auto box = states.pressed ? nuski::ui::inset(bounds, 1.f, 1.f) : bounds;
        c.fill(p, box, color_, 5.f);
        const auto border = hovered ? c.theme.borderStrong : c.theme.border;
        c.outline(p, box, border, 5.f, hovered ? 1.5f : 1.f);
    }

private:
    nuski::Color color_{255, 255, 255, 255};
};

class ThemeEditor::PreviewPanel final : public nuski::ui::Widget {
public:
    PreviewPanel() : Widget(nuski::ui::SemanticRole::Panel, "Live preview") {
        semanticId = "themePreview";
        minSize = {250.f, 280.f};
        preferred = {280.f, 320.f};
        flexGrow = 2.f;
    }

    void set_palette(const AppPalette& palette) {
        palette_ = palette;
        tokens_ = theme_tokens_for(palette);
    }

    nuski::gfx::SizeF measure(float, float) override {
        return sized({280.f, 320.f});
    }

    void paint(nuski::gfx::Painter& p, nuski::ui::UiContext& c) override {
        const ScopedTheme guard(c, tokens_);
        c.fill(p, bounds, c.theme.window, 8.f);
        c.outline(p, bounds, c.theme.border, 8.f, 1.f);

        const auto inner = nuski::ui::inset(bounds, 10.f, 10.f);
        if (inner.width <= 0.f || inner.height <= 0.f) return;

        float y = inner.y;
        c.text(p, {inner.x, y, inner.width, 18.f}, "Live preview", c.theme.text, 13.f);
        y += 24.f;

        paint_search(p, c, {inner.x, y, inner.width, 28.f});
        y += 36.f;

        const float task_height = 100.f;
        paint_tasks(p, c, {inner.x, y, inner.width, task_height});
        y += task_height + 8.f;

        const float footer_height = 56.f;
        const float notes_height = std::max(44.f, inner.bottom() - y - footer_height - 8.f);
        paint_notes(p, c, {inner.x, y, inner.width, notes_height});
        y += notes_height + 8.f;

        paint_footer(p, c, {inner.x, y, inner.width, std::max(0.f, inner.bottom() - y)});
    }

private:
    void paint_search(nuski::gfx::Painter& p, nuski::ui::UiContext& c, nuski::gfx::RectF box) const {
        c.fill(p, box, c.theme.surface, 5.f);
        c.outline(p, box, c.theme.border, 5.f, 1.f);
        c.text(p, nuski::ui::inset(box, 8.f, 0.f), "Filter tasks\xe2\x80\xa6", c.theme.textMuted, 13.f);
    }

    void paint_task_row(nuski::gfx::Painter& p,
                        nuski::ui::UiContext& c,
                        nuski::gfx::RectF row,
                        std::string_view title,
                        std::string_view state,
                        nuski::Color bg,
                        nuski::Color title_fg,
                        nuski::Color state_fg) const {
        c.fill(p, row, bg, 0.f);
        const float state_w = std::min(88.f, row.width * 0.38f);
        const float title_w = std::max(0.f, row.width - state_w - 16.f);
        c.text(p, {row.x + 8.f, row.y, title_w, row.height}, title, title_fg, 12.f);
        c.text(p, {row.right() - state_w - 6.f, row.y, state_w, row.height}, state, state_fg, 12.f);
    }

    void paint_tasks(nuski::gfx::Painter& p, nuski::ui::UiContext& c, nuski::gfx::RectF box) const {
        c.fill(p, box, c.theme.surface, 5.f);
        const auto inner = nuski::ui::inset(box, 1.f, 1.f);
        const float header_h = 22.f;
        const float row_h = std::max(18.f, (inner.height - header_h) / 3.f);

        paint_task_row(p, c, {inner.x, inner.y, inner.width, header_h},
                       "Task", "State", c.theme.surfaceRaised, c.theme.textSecondary, c.theme.textSecondary);
        c.fill(p, {inner.x, inner.y + header_h - 1.f, inner.width, 1.f}, c.theme.divider, 0.f);

        const float r0 = inner.y + header_h;
        paint_task_row(p, c, {inner.x, r0, inner.width, row_h},
                       "Plan the week", "To do", c.theme.surface, c.theme.text, c.theme.textSecondary);
        paint_task_row(p, c, {inner.x, r0 + row_h, inner.width, row_h},
                       "Selected task", "In progress", c.theme.selection, c.theme.onSelection, c.theme.onSelection);
        paint_task_row(p, c, {inner.x, r0 + row_h * 2.f, inner.width, row_h},
                       "Review notes", "Waiting", c.theme.surfaceSunken, c.theme.text, c.theme.textSecondary);

        c.outline(p, box, c.theme.border, 5.f, 1.f);
    }

    void paint_notes(nuski::gfx::Painter& p, nuski::ui::UiContext& c, nuski::gfx::RectF box) const {
        c.fill(p, box, c.theme.surface, 5.f);
        c.outline(p, box, c.theme.border, 5.f, 1.f);
        const auto text_box = nuski::ui::inset(box, 8.f, 6.f);
        draw_wrapped_preview_text(
            p, c, text_box,
            "Task notes\n\nSee how your text and editor background work together.",
            12.f, c.theme.text);
    }

    void paint_footer(nuski::gfx::Painter& p, nuski::ui::UiContext& c, nuski::gfx::RectF box) const {
        const std::string_view link_text = "Example link";
        const nuski::gfx::RectF link_box{box.x, box.y, box.width, 20.f};
        c.text(p, link_box, link_text, c.theme.link, 13.f);
        const float underline_w = std::min(box.width, c.width(link_text, 13.f));
        c.fill(p, {box.x, box.y + 17.f, underline_w, 1.f}, c.theme.link, 0.f);

        const float btn_y = box.y + 24.f;
        const float btn_h = std::min(30.f, std::max(0.f, box.bottom() - btn_y));
        const float gap = 8.f;
        const float btn_w = std::max(0.f, (box.width - gap) * 0.5f);

        const nuski::gfx::RectF active_btn{box.x, btn_y, btn_w, btn_h};
        c.fill(p, active_btn, c.theme.surfaceRaised, 6.f);
        c.outline(p, active_btn, c.theme.border, 6.f, 1.f);
        c.text(p, nuski::ui::inset(active_btn, 6.f, 0.f), "New task", palette_.button_text, 13.f, true);

        const nuski::gfx::RectF disabled_btn{box.x + btn_w + gap, btn_y, btn_w, btn_h};
        c.fill(p, disabled_btn, c.theme.surfaceSunken, 6.f);
        c.outline(p, disabled_btn, c.theme.divider, 6.f, 1.f);
        c.text(p, nuski::ui::inset(disabled_btn, 6.f, 0.f), "Disabled", c.theme.textDisabled, 13.f, true);
    }

    AppPalette palette_{};
    nuski::ThemeTokens tokens_{};
};

ThemeEditor::ThemeEditor(Settings& working, nuski::ui::OverlayStack* overlays)
    : FlexBox(nuski::ui::Direction::Column, 10.f, 0.f), working_(working), overlays_(overlays) {
    semanticId = "themeEditor";
    accessibleName = "Theme editor";
    build_header();
    build_columns();
    build_footer();
    select_preset(presets_->currentIndex(), false);
}

void ThemeEditor::build_header() {
    std::vector<std::string> labels;
    labels.reserve(theme_presets().size());
    for (const auto& preset : theme_presets()) labels.push_back(preset.label);

    const std::size_t initial_index = find_preset_index(working_.theme);
    presets_ = &emplace<nuski::ui::ComboBox>(std::move(labels), initial_index);
    presets_->semanticId = "themePreset";
    presets_->accessibleName = "Theme preset";
    keep(presets_->changed.connect(nuski::WeakRef<ThemeEditor>(*this),
                                   [](ThemeEditor& editor, std::size_t index) {
                                       editor.select_preset(index, true);
                                   }));

    description_ = &emplace<nuski::ui::Label>("", 13.f, true);
    description_->wordWrap = true;

    auto& hint = emplace<nuski::ui::Label>(
        "Choose a preset, then override any colors below. Blank fields use the preset. "
        "Each preset remembers its own overrides. OK applies; Cancel discards changes. "
        "Task rules and tag colors are set on their own tabs.",
        13.f, true);
    hint.wordWrap = true;
}

void ThemeEditor::build_columns() {
    auto& columns = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 12.f);
    columns.flexGrow = 1.f;
    columns.minSize.height = 280.f;

    auto& scroll = columns.emplace<nuski::ui::ScrollArea>();
    scroll.flexGrow = 3.f;
    scroll.minSize.width = 280.f;

    auto& form = scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 6.f, 4.f);
    for (const auto& role : theme_color_roles()) {
        add_color_row(form, role);
    }

    preview_ = &columns.emplace<PreviewPanel>();
}

void ThemeEditor::build_footer() {
    feedback_ = &emplace<nuski::ui::Label>("", 13.f, true);
    feedback_->semanticId = "themeFeedback";
    feedback_->wordWrap = true;

    auto& reset = emplace<nuski::ui::Button>("Reset this preset's colors", nuski::ui::ButtonVariant::Tonal);
    reset.semanticId = "resetThemeColors";
    keep(reset.clicked.connect(nuski::WeakRef<ThemeEditor>(*this), [](ThemeEditor& editor) {
        editor.working_.theme_overrides.erase(editor.working_.theme);
        editor.refresh_fields();
        editor.changed.emit();
    }));
}

void ThemeEditor::add_color_row(nuski::ui::FlexBox& form, const ThemeColorRole& role) {
    auto& row = form.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
    row.align = nuski::ui::Align::Center;

    auto& label = row.emplace<nuski::ui::Label>(role.label, 13.f);
    label.preferred.width = 176.f;
    label.minSize.width = 136.f;
    label.flexShrink = 0.f;

    auto& field = row.emplace<nuski::ui::LineEdit>();
    field.semanticId = "themeColor_" + role.key;
    field.accessibleName = role.label;
    field.tooltip = "An opaque #RRGGBB color, or leave blank to inherit the preset";
    field.monospace = true;
    field.minSize.width = 88.f;
    field.flexGrow = 1.f;

    const std::string lower_label = to_lower_ascii(role.label);
    auto& choose = row.emplace<SwatchButton>("Choose " + lower_label);
    choose.semanticId = "themeSwatch_" + role.key;

    auto& reset = row.emplace<nuski::ui::ToolButton>("\xe2\x86\xba", "Reset " + lower_label + " to preset");
    reset.semanticId = "themeReset_" + role.key;
    reset.flexShrink = 0.f;
    apply_tool_button_icon(reset, "undo-2");

    fields_[role.key] = &field;
    swatches_[role.key] = &choose;

    keep(field.changed.connect(nuski::WeakRef<ThemeEditor>(*this),
                               [key = role.key](ThemeEditor& editor, const std::string& text) {
                                   editor.change_color(key, text);
                               }));
    keep(reset.clicked.connect(nuski::WeakRef<nuski::ui::LineEdit>(field),
                               [](nuski::ui::LineEdit& edit) { edit.setText({}); }));
    keep(choose.clicked.connect(nuski::WeakRef<ThemeEditor>(*this),
                                [role, field_ref = nuski::WeakRef<nuski::ui::LineEdit>(field)](ThemeEditor& editor) {
                                    field_ref.invoke([&](nuski::ui::LineEdit& edit) {
                                        editor.open_picker_for(role, edit);
                                    });
                                }));
}

void ThemeEditor::set_overlays(nuski::ui::OverlayStack* overlays) {
    overlays_ = overlays;
}

bool ThemeEditor::valid() const {
    return std::all_of(fields_.begin(), fields_.end(), [](const auto& pair) {
        const auto value = trim_ascii(pair.second->text());
        return value.empty() || valid_theme_color(value);
    });
}

void ThemeEditor::select_preset(std::size_t index, bool emit_change) {
    const auto& presets = theme_presets();
    if (presets.empty()) return;
    const auto& chosen = presets[std::min(index, presets.size() - 1)];
    working_.theme = chosen.id;
    description_->accessibleName = chosen.description;
    refresh_fields();
    if (emit_change) changed.emit();
}

void ThemeEditor::change_color(const std::string& key, const std::string& value) {
    if (syncing_) return;
    const auto trimmed = trim_ascii(value);
    if (trimmed.empty()) {
        if (auto it = working_.theme_overrides.find(working_.theme); it != working_.theme_overrides.end()) {
            it->second.erase(key);
            if (it->second.empty()) working_.theme_overrides.erase(it);
        }
    } else if (valid_theme_color(trimmed)) {
        working_.theme_overrides[working_.theme][key] = to_lower_ascii(trimmed);
    }
    refresh_preview();
    changed.emit();
}

void ThemeEditor::open_picker_for(const ThemeColorRole& role, nuski::ui::LineEdit& field) {
    auto* stack = overlays_ ? overlays_ : nuski::ui::OverlayStack::ancestor(*this);
    auto* ctx = contextPtr();
    if (!stack || !ctx) return;

    const auto palette = theme_palette(working_.theme, theme_overrides(working_), system_theme_palette());
    const auto initial = palette.color(role.role);
    const auto contrast_bg = contrast_partner_color(role.role, palette);
    const nuski::WeakRef<nuski::ui::LineEdit> field_ref(field);
    open_color_picker(
        *stack,
        *ctx,
        role.label,
        initial,
        [field_ref](nuski::Color picked) {
            const std::string hex = format_hex_color(picked);
            field_ref.invoke([&](nuski::ui::LineEdit& edit) { edit.setText(hex); });
        },
        contrast_bg);
}

void ThemeEditor::refresh_fields() {
    const auto base = theme_palette(working_.theme, {}, system_theme_palette());
    const auto& overrides = theme_overrides(working_);
    {
        const ScopedSync guard(syncing_);
        for (const auto& role : theme_color_roles()) {
            auto* field = fields_.at(role.key);
            const auto found = overrides.find(role.key);
            field->placeholder = format_hex_color(base.color(role.role));
            field->setText(found == overrides.end() ? std::string{} : found->second);
        }
    }
    refresh_preview();
}

void ThemeEditor::refresh_preview() {
    const auto palette = theme_palette(working_.theme, theme_overrides(working_), system_theme_palette());
    preview_->set_palette(palette);
    for (const auto& role : theme_color_roles()) {
        const auto color = palette.color(role.role);
        const std::string hex = format_hex_color(color);
        auto* swatch = swatches_.at(role.key);
        swatch->set_color(color);
        swatch->tooltip = "Choose " + to_lower_ascii(role.label) + " (" + hex + ")";
    }
    if (!valid()) {
        feedback_->accessibleName =
            "Enter colors as #RRGGBB, or clear a field to use the preset. Preview shows the last valid colors.";
        return;
    }
    const double text_ratio = color_contrast(palette.text, palette.surface);
    const double selection_ratio = color_contrast(palette.selected_text, palette.accent);
    feedback_->accessibleName = format_contrast_feedback(text_ratio, selection_ratio);
}

}  // namespace todobench
