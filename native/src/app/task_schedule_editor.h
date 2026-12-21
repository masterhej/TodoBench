// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/time_types.h"

#include <nuski/core/signal.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/layout.h>
#include <nuski/ui/overlays.h>
#include <nuski/ui/rich_controls.h>

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace todobench {

struct RecurrenceEditState {
    bool enabled{false};
    std::string mode{"fixed_calendar"};
    int interval{1};
    std::string unit{"days"};
    std::vector<int> weekdays;
    int month_day{0};
    int month{0};
    bool reset_checklist{true};
};

struct ReminderEditItem {
    std::string id;
    int minutes_before{0};
};

bool recurrence_enabled(const std::string& yaml);
std::string recurrence_summary(const std::string& yaml);
std::string reminders_summary(const std::string& yaml);

RecurrenceEditState parse_recurrence_edit_state(const std::string& yaml);
std::string apply_recurrence_edit(const std::string& original_yaml,
                                  const RecurrenceEditState& state);
std::vector<ReminderEditItem> parse_reminder_edit_items(const std::string& yaml);
std::string apply_reminders_edit(const std::string& original_yaml,
                                 const std::vector<ReminderEditItem>& items);

class RecurrenceEditorDialog final : public nuski::ui::ModalDialog {
public:
    RecurrenceEditorDialog(std::string original_yaml, CivilDate due_date);

    RecurrenceEditState current_state() const;
    void try_save();
    bool onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) override;

    nuski::Signal<std::string> saved;

private:
    void build_form(const RecurrenceEditState& initial);
    void build_weekdays(const RecurrenceEditState& initial);
    void build_footer(const RecurrenceEditState& initial);
    void sync_validation_warning();

    std::string original_yaml_;
    CivilDate due_date_;
    nuski::ui::CheckBox* enabled_{nullptr};
    nuski::ui::ComboBox* mode_combo_{nullptr};
    nuski::ui::SpinBox* interval_spin_{nullptr};
    nuski::ui::ComboBox* unit_combo_{nullptr};
    nuski::ui::SpinBox* month_day_spin_{nullptr};
    nuski::ui::ComboBox* month_combo_{nullptr};
    std::array<nuski::ui::CheckBox*, 7> weekday_checks_{};
    nuski::ui::CheckBox* reset_check_{nullptr};
    nuski::ui::StatusPill* validation_warning_{nullptr};
};

class RemindersEditorDialog final : public nuski::ui::ModalDialog {
public:
    explicit RemindersEditorDialog(std::string original_yaml);

    const std::vector<ReminderEditItem>& items() const noexcept { return items_; }
    void add_reminder(int minutes_before = 60);
    void remove_selected_reminder();
    void try_save();
    bool onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) override;

    nuski::Signal<std::string> saved;

private:
    void build_body();
    void build_buttons();
    void rebuild_rows();
    void select_row(std::size_t index);

    std::string original_yaml_;
    std::vector<ReminderEditItem> items_;
    std::size_t selected_index_{0};
    nuski::ui::FlexBox* rows_box_{nullptr};
    std::vector<nuski::ui::Button*> row_buttons_;
    std::vector<nuski::ScopedConnection> row_connections_;
    nuski::ui::Button* remove_button_{nullptr};
};

RecurrenceEditorDialog& open_recurrence_editor(nuski::ui::OverlayStack& overlays,
                                               nuski::ui::UiContext& ctx,
                                               std::string yaml,
                                               CivilDate due_date,
                                               std::function<void(std::string)> on_saved);

RemindersEditorDialog& open_reminders_editor(nuski::ui::OverlayStack& overlays,
                                             nuski::ui::UiContext& ctx,
                                             std::string yaml,
                                             std::function<void(std::string)> on_saved);

}  // namespace todobench
