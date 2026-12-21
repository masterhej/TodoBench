// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/color_picker.h"

#include "app/theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <nuski/ui/controls.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/layout.h>
#include <nuski/ui/text_controls.h>
#include <string_view>
#include <utility>

namespace todobench {
namespace {

struct ScopedSync {
    bool& flag;
    explicit ScopedSync(bool& target) noexcept : flag(target) { flag = true; }
    ~ScopedSync() { flag = false; }
    ScopedSync(const ScopedSync&) = delete;
    ScopedSync& operator=(const ScopedSync&) = delete;
};

struct HslColor {
    float h{};
    float s{};
    float l{};
};

struct RgbFloat {
    float r{};
    float g{};
    float b{};
};

constexpr nuski::Color opaque_color(nuski::Color color) noexcept {
    return {color.r, color.g, color.b, 255};
}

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

float hue_degrees(float r, float g, float b, float max_c, float delta) noexcept {
    float raw = 0.f;
    if (max_c == r) {
        raw = 60.f * std::fmod((g - b) / delta, 6.f);
    } else if (max_c == g) {
        raw = 60.f * ((b - r) / delta + 2.f);
    } else {
        raw = 60.f * ((r - g) / delta + 4.f);
    }
    return raw < 0.f ? raw + 360.f : raw;
}

HslColor rgb_to_hsl(nuski::Color color) noexcept {
    const float r = static_cast<float>(color.r) / 255.f;
    const float g = static_cast<float>(color.g) / 255.f;
    const float b = static_cast<float>(color.b) / 255.f;
    const float max_c = std::max({r, g, b});
    const float min_c = std::min({r, g, b});
    const float delta = max_c - min_c;
    const float l = 0.5f * (max_c + min_c);
    if (delta <= 1e-6f) return {0.f, 0.f, std::clamp(l * 100.f, 0.f, 100.f)};
    const float denom = 1.f - std::abs(2.f * l - 1.f);
    const float s = denom > 1e-6f ? (delta / denom) : 0.f;
    return {
        std::clamp(hue_degrees(r, g, b, max_c, delta), 0.f, 360.f),
        std::clamp(s * 100.f, 0.f, 100.f),
        std::clamp(l * 100.f, 0.f, 100.f),
    };
}

RgbFloat hsl_sector_rgb(int sector, float chroma, float second) noexcept {
    switch (std::clamp(sector, 0, 5)) {
    case 0: return {chroma, second, 0.f};
    case 1: return {second, chroma, 0.f};
    case 2: return {0.f, chroma, second};
    case 3: return {0.f, second, chroma};
    case 4: return {second, 0.f, chroma};
    default: return {chroma, 0.f, second};
    }
}

std::uint8_t float_to_byte(float value) noexcept {
    return static_cast<std::uint8_t>(std::clamp<long>(std::lround(value * 255.f), 0L, 255L));
}

nuski::Color hsl_to_rgb(float hue, float sat_pct, float light_pct) noexcept {
    float h = std::fmod(hue, 360.f);
    if (h < 0.f) h += 360.f;
    const float s = std::clamp(sat_pct, 0.f, 100.f) / 100.f;
    const float l = std::clamp(light_pct, 0.f, 100.f) / 100.f;
    const float chroma = (1.f - std::abs(2.f * l - 1.f)) * s;
    const float second = chroma * (1.f - std::abs(std::fmod(h / 60.f, 2.f) - 1.f));
    const float match = l - chroma * 0.5f;
    const auto rgb = hsl_sector_rgb(static_cast<int>(h / 60.f) % 6, chroma, second);
    return {
        float_to_byte(rgb.r + match),
        float_to_byte(rgb.g + match),
        float_to_byte(rgb.b + match),
        255,
    };
}

std::string format_rgb_readout(nuski::Color color) {
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "RGB: %u, %u, %u",
                                      static_cast<unsigned>(color.r),
                                      static_cast<unsigned>(color.g),
                                      static_cast<unsigned>(color.b));
    if (written <= 0) return {};
    return std::string(buffer, static_cast<std::size_t>(std::min<int>(written, static_cast<int>(sizeof(buffer) - 1))));
}

std::string format_contrast_readout(double ratio) {
    const char* rating = ratio >= 4.5 ? "AA" : (ratio >= 3.0 ? "Large" : "Low");
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "Contrast: %.1f:1 (%s)", ratio, rating);
    if (written <= 0) return {};
    return std::string(buffer, static_cast<std::size_t>(std::min<int>(written, static_cast<int>(sizeof(buffer) - 1))));
}

}  // namespace

class ColorPickerDialog::SwatchWidget final : public nuski::ui::Widget {
public:
    SwatchWidget() : Widget(nuski::ui::SemanticRole::Image, "Selected color preview") {
        semanticId = "colorPickerSwatch";
        preferred = {88.f, 72.f};
        minSize = {88.f, 72.f};
        flexShrink = 0.f;
    }

    void set_color(nuski::Color color) {
        color_ = opaque_color(color);
        value = format_hex_color(color_);
    }

    void paint(nuski::gfx::Painter& p, nuski::ui::UiContext& c) override {
        c.fill(p, bounds, color_, 8.f);
        c.outline(p, bounds, c.theme.borderStrong, 8.f, 1.f);
    }

private:
    nuski::Color color_{255, 255, 255, 255};
};

ColorPickerDialog::ColorPickerDialog(std::string title,
                                     nuski::Color initial,
                                     std::optional<nuski::Color> contrast_bg)
    : ModalDialog(std::move(title)), current_(opaque_color(initial)), contrast_bg_(contrast_bg) {
    semanticId = "colorPickerDialog";
    preferred.width = 420.f;
    minSize.width = 360.f;
    build_preview_section();
    build_sliders_section();
    build_buttons();
    keep(finished.connect(nuski::WeakRef<ColorPickerDialog>(*this),
                          [](ColorPickerDialog& dlg, bool accepted) {
                              if (accepted) dlg.colorChosen.emit(dlg.current_);
                          }));
    set_color(current_);
}

void ColorPickerDialog::build_preview_section() {
    auto& top = body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 12.f);
    top.align = nuski::ui::Align::Center;
    swatch_ = &top.emplace<SwatchWidget>();

    auto& info = top.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 6.f);
    info.flexGrow = 1.f;

    auto& hex_row = info.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
    hex_row.align = nuski::ui::Align::Center;
    auto& hex_label = hex_row.emplace<nuski::ui::Label>("Hex");
    hex_label.preferred.width = 36.f;
    hex_label.flexShrink = 0.f;

    hex_edit_ = &hex_row.emplace<nuski::ui::LineEdit>();
    hex_edit_->semanticId = "colorPickerHex";
    hex_edit_->accessibleName = "Hex color";
    hex_edit_->placeholder = "#rrggbb";
    hex_edit_->monospace = true;
    hex_edit_->flexGrow = 1.f;
    keep(hex_edit_->changed.connect(nuski::WeakRef<ColorPickerDialog>(*this),
                                    [](ColorPickerDialog& dlg, const std::string& text) {
                                        dlg.sync_from_hex(text);
                                    }));
    keep(hex_edit_->enterPressed.connect(nuski::WeakRef<ColorPickerDialog>(*this),
                                         [](ColorPickerDialog& dlg) {
                                             if (dlg.ok_button_ && dlg.ok_button_->states.enabled) dlg.accept();
                                         }));
    keep(hex_edit_->escapePressed.connect(nuski::WeakRef<ColorPickerDialog>(*this),
                                          &ColorPickerDialog::reject));

    rgb_label_ = &info.emplace<nuski::ui::Label>("", 13.f, true);
    rgb_label_->semanticId = "colorPickerRgb";

    if (contrast_bg_.has_value()) {
        contrast_label_ = &info.emplace<nuski::ui::Label>("", 13.f, true);
        contrast_label_->semanticId = "colorPickerContrast";
    }
}

void ColorPickerDialog::build_sliders_section() {
    hue_slider_ = &add_slider_row("Hue", "colorPickerHue", 360.f, hue_value_);
    sat_slider_ = &add_slider_row("Saturation", "colorPickerSaturation", 100.f, sat_value_);
    light_slider_ = &add_slider_row("Lightness", "colorPickerLightness", 100.f, light_value_);

    error_label_ = &body.emplace<nuski::ui::Label>("", 12.f, true);
    error_label_->semanticId = "colorPickerError";
    error_label_->wordWrap = true;
    error_label_->visible = false;
}

nuski::ui::Slider& ColorPickerDialog::add_slider_row(const std::string& label_text,
                                                     std::string semantic_id,
                                                     float max_value,
                                                     nuski::ui::Label*& value_label) {
    auto& row = body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
    row.align = nuski::ui::Align::Center;

    auto& title = row.emplace<nuski::ui::Label>(label_text, 13.f);
    title.preferred.width = 76.f;
    title.flexShrink = 0.f;

    auto& slider = row.emplace<nuski::ui::Slider>(0.f, max_value, 0.f, 1.f);
    slider.semanticId = std::move(semantic_id);
    slider.accessibleName = label_text;
    slider.flexGrow = 1.f;
    keep(slider.valueChanged.connect(nuski::WeakRef<ColorPickerDialog>(*this),
                                     [](ColorPickerDialog& dlg, float) { dlg.sync_from_sliders(); }));

    value_label = &row.emplace<nuski::ui::Label>("", 13.f, true);
    value_label->preferred.width = 44.f;
    value_label->flexShrink = 0.f;
    return slider;
}

void ColorPickerDialog::build_buttons() {
    auto& cancel = buttonBar.emplace<nuski::ui::Button>("Cancel", nuski::ui::ButtonVariant::Ghost);
    cancel.semanticId = "colorPickerCancel";
    keep(cancel.clicked.connect(nuski::WeakRef<ColorPickerDialog>(*this), &ColorPickerDialog::reject));

    ok_button_ = &buttonBar.emplace<nuski::ui::Button>("OK", nuski::ui::ButtonVariant::Primary);
    ok_button_->semanticId = "colorPickerAccept";
    keep(ok_button_->clicked.connect(nuski::WeakRef<ColorPickerDialog>(*this), &ColorPickerDialog::accept));
}

void ColorPickerDialog::set_color(nuski::Color color) {
    current_ = opaque_color(color);
    sync_sliders_to_color(current_);
    {
        const ScopedSync guard(syncing_);
        hex_edit_->setText(format_hex_color(current_));
    }
    update_readouts(true);
}

void ColorPickerDialog::sync_sliders_to_color(nuski::Color color) {
    const auto hsl = rgb_to_hsl(color);
    const ScopedSync guard(syncing_);
    hue_slider_->setValue(std::round(hsl.h));
    sat_slider_->setValue(std::round(hsl.s));
    light_slider_->setValue(std::round(hsl.l));
}

void ColorPickerDialog::sync_from_sliders() {
    if (syncing_) return;
    current_ = hsl_to_rgb(hue_slider_->value(), sat_slider_->value(), light_slider_->value());
    {
        const ScopedSync guard(syncing_);
        hex_edit_->setText(format_hex_color(current_));
    }
    update_readouts(true);
}

void ColorPickerDialog::sync_from_hex(const std::string& text) {
    if (syncing_) return;
    const auto parsed = parse_hex_color(trim_ascii(text));
    if (!parsed) {
        update_readouts(false);
        return;
    }
    current_ = *parsed;
    sync_sliders_to_color(current_);
    update_readouts(true);
}

void ColorPickerDialog::update_readouts(bool hex_valid) {
    swatch_->set_color(current_);
    hue_value_->accessibleName = std::to_string(std::lround(hue_slider_->value())) + "\xc2\xb0";
    sat_value_->accessibleName = std::to_string(std::lround(sat_slider_->value())) + "%";
    light_value_->accessibleName = std::to_string(std::lround(light_slider_->value())) + "%";
    rgb_label_->accessibleName = format_rgb_readout(current_);
    if (contrast_label_ && contrast_bg_.has_value()) {
        contrast_label_->accessibleName = format_contrast_readout(color_contrast(current_, *contrast_bg_));
    }
    error_label_->visible = !hex_valid;
    error_label_->accessibleName = hex_valid ? std::string{} : std::string("Enter a valid #RRGGBB color.");
    if (ok_button_) ok_button_->states.enabled = hex_valid;
}

ColorPickerDialog& open_color_picker(
    nuski::ui::OverlayStack& overlays,
    nuski::ui::UiContext& ctx,
    std::string title,
    nuski::Color initial,
    std::function<void(nuski::Color)> on_picked,
    std::optional<nuski::Color> contrast_bg) {
    auto dialog = std::make_unique<ColorPickerDialog>(std::move(title), initial, contrast_bg);
    auto& ref = static_cast<ColorPickerDialog&>(overlays.push(std::move(dialog), ctx));
    if (on_picked) {
        ref.keep(ref.colorChosen.connect(std::move(on_picked)));
    }
    return ref;
}

}  // namespace todobench
