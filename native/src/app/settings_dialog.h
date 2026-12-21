// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "storage/settings_codec.h"

#include <functional>
#include <memory>
#include <nuski/core/signal.h>
#include <nuski/ui/overlays.h>
#include <string>
#include <string_view>
#include <unordered_map>

namespace nuski {
class ThreadPool;
}  // namespace nuski

namespace nuski::ui {
class LineEdit;
class OverlayStack;
class UiContext;
}  // namespace nuski::ui

namespace todobench {

class SettingsDialog final : public nuski::ui::ModalDialog {
public:
    SettingsDialog(const Settings& initial,
                   std::unordered_map<std::string, std::string> project_names,
                   bool tray_available,
                   bool open_appearance = false,
                   nuski::ui::OverlayStack* overlays = nullptr,
                   nuski::ThreadPool* dialog_pool = nullptr);
    ~SettingsDialog() override;

    void set_overlays(nuski::ui::OverlayStack* overlays);
    [[nodiscard]] const Settings& working_settings() const noexcept;
    bool try_apply();

    nuski::Signal<Settings> settingsApplied;

private:
    class Impl;
    friend class Impl;

    void select_tab(std::string_view key);
    void open_color_picker_for(nuski::ui::LineEdit& field, const std::string& title);
    void choose_project_icon(nuski::ui::LineEdit& field);
    bool onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) override;

    std::unique_ptr<Impl> impl_;
};

SettingsDialog& open_settings_dialog(
    nuski::ui::OverlayStack& overlays,
    nuski::ui::UiContext& ctx,
    const Settings& current,
    const std::unordered_map<std::string, std::string>& project_names,
    bool tray_available,
    bool open_appearance,
    std::function<void(Settings)> on_applied,
    nuski::ThreadPool* dialog_pool = nullptr);

}  // namespace todobench
