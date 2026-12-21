// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <nuski/core/signal.h>
#include <nuski/core/theme.h>
#include <nuski/ui/overlays.h>
#include <optional>
#include <string>

namespace nuski::ui {
class Button;
class Label;
class LineEdit;
class OverlayStack;
class Slider;
class UiContext;
}  // namespace nuski::ui

namespace todobench {

class ColorPickerDialog final : public nuski::ui::ModalDialog {
public:
    ColorPickerDialog(std::string title,
                      nuski::Color initial,
                      std::optional<nuski::Color> contrast_bg = std::nullopt);

    [[nodiscard]] nuski::Color selected_color() const noexcept { return current_; }
    void set_color(nuski::Color color);

    nuski::Signal<nuski::Color> colorChosen;

private:
    class SwatchWidget;

    void build_preview_section();
    void build_sliders_section();
    void build_buttons();
    nuski::ui::Slider& add_slider_row(const std::string& label_text,
                                      std::string semantic_id,
                                      float max_value,
                                      nuski::ui::Label*& value_label);
    void sync_from_sliders();
    void sync_from_hex(const std::string& text);
    void sync_sliders_to_color(nuski::Color color);
    void update_readouts(bool hex_valid);

    nuski::Color current_{};
    std::optional<nuski::Color> contrast_bg_;
    bool syncing_{false};
    SwatchWidget* swatch_{nullptr};
    nuski::ui::LineEdit* hex_edit_{nullptr};
    nuski::ui::Label* rgb_label_{nullptr};
    nuski::ui::Label* contrast_label_{nullptr};
    nuski::ui::Label* error_label_{nullptr};
    nuski::ui::Slider* hue_slider_{nullptr};
    nuski::ui::Slider* sat_slider_{nullptr};
    nuski::ui::Slider* light_slider_{nullptr};
    nuski::ui::Label* hue_value_{nullptr};
    nuski::ui::Label* sat_value_{nullptr};
    nuski::ui::Label* light_value_{nullptr};
    nuski::ui::Button* ok_button_{nullptr};
};

ColorPickerDialog& open_color_picker(
    nuski::ui::OverlayStack& overlays,
    nuski::ui::UiContext& ctx,
    std::string title,
    nuski::Color initial,
    std::function<void(nuski::Color)> on_picked,
    std::optional<nuski::Color> contrast_bg = std::nullopt);

}  // namespace todobench
