// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/theme.h"

#include <cstddef>
#include <nuski/core/signal.h>
#include <nuski/ui/layout.h>
#include <string>
#include <unordered_map>

namespace nuski::ui {
class ComboBox;
class Label;
class LineEdit;
class OverlayStack;
}  // namespace nuski::ui

namespace todobench {

// Edits the Settings dialog's working copy. The application changes only on OK.
class ThemeEditor final : public nuski::ui::FlexBox {
public:
    explicit ThemeEditor(Settings& working, nuski::ui::OverlayStack* overlays = nullptr);

    [[nodiscard]] bool valid() const;
    void set_overlays(nuski::ui::OverlayStack* overlays);

    nuski::Signal<> changed;

private:
    class SwatchButton;
    class PreviewPanel;

    void build_header();
    void build_columns();
    void build_footer();
    void add_color_row(nuski::ui::FlexBox& form, const ThemeColorRole& role);
    void select_preset(std::size_t index, bool emit_change);
    void change_color(const std::string& key, const std::string& value);
    void open_picker_for(const ThemeColorRole& role, nuski::ui::LineEdit& field);
    void refresh_fields();
    void refresh_preview();

    Settings& working_;
    nuski::ui::OverlayStack* overlays_{nullptr};
    bool syncing_{false};
    nuski::ui::ComboBox* presets_{nullptr};
    nuski::ui::Label* description_{nullptr};
    nuski::ui::Label* feedback_{nullptr};
    PreviewPanel* preview_{nullptr};
    std::unordered_map<std::string, nuski::ui::LineEdit*> fields_;
    std::unordered_map<std::string, SwatchButton*> swatches_;
};

}  // namespace todobench
