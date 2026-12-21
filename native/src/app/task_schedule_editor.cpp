// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/task_schedule_editor.h"

#include <nuski/core/crypto.h>
#include <nuski/ui/scroll_area.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace todobench {
namespace {

constexpr std::array<std::string_view, 2> kModeValues{"fixed_calendar", "after_completion"};
constexpr std::array<std::string_view, 4> kUnitValues{"days", "weeks", "months", "years"};
constexpr std::array<std::string_view, 7> kWeekdayNames{"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
constexpr std::array<std::string_view, 13> kMonthOptions{
    "Use due date", "January", "February", "March",     "April",   "May",      "June",
    "July",         "August",  "September", "October", "November", "December",
};
constexpr std::array<std::string_view, 8> kKnownRecurrenceKeys{
    "enabled", "mode", "interval", "unit", "weekdays", "month_day", "month", "reset_checklist",
};

std::optional<YAML::Node> load_yaml(const std::string& text) {
    if (text.empty() || text == "null") {
        return std::nullopt;
    }
    try {
        return YAML::Load(text);
    } catch (const YAML::Exception&) {
        return std::nullopt;
    }
}

template <class T>
T read_yaml_field(const YAML::Node& node, const char* key, T fallback) {
    const auto field = node[key];
    if (!field || field.IsNull()) {
        return fallback;
    }
    try {
        return field.as<T>();
    } catch (const YAML::Exception&) {
        return fallback;
    }
}

std::string unit_label(const std::string& unit, int interval) {
    auto label = unit;
    if (interval == 1 && !label.empty() && label.back() == 's') {
        label.pop_back();
    }
    return label;
}

std::string weekday_summary(const std::vector<int>& weekdays) {
    std::string joined;
    for (const int day : weekdays) {
        if (day < 1 || day > 7) {
            continue;
        }
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += kWeekdayNames[static_cast<std::size_t>(day - 1)];
    }
    return joined;
}

std::string format_quantity_before(int value, std::string_view unit) {
    std::string out = std::to_string(value) + " ";
    out += unit;
    if (value != 1) {
        out += 's';
    }
    out += " before";
    return out;
}

std::string reminder_offset_label(int minutes) {
    if (minutes == 0) {
        return "At the due time";
    }
    if (minutes % 10080 == 0) {
        return format_quantity_before(minutes / 10080, "week");
    }
    if (minutes % 1440 == 0) {
        return format_quantity_before(minutes / 1440, "day");
    }
    if (minutes % 60 == 0) {
        return format_quantity_before(minutes / 60, "hour");
    }
    return format_quantity_before(minutes, "minute");
}

std::string dump_recurrence(const RecurrenceEditState& state) {
    if (!state.enabled) {
        return "null";
    }
    YAML::Node node;
    node["enabled"] = true;
    node["mode"] = state.mode;
    node["interval"] = std::max(1, state.interval);
    node["unit"] = state.unit;
    for (const int day : state.weekdays) {
        node["weekdays"].push_back(day);
    }
    if (state.month_day > 0) {
        node["month_day"] = state.month_day;
    }
    if (state.month > 0) {
        node["month"] = state.month;
    }
    node["reset_checklist"] = state.reset_checklist;
    return YAML::Dump(node);
}

std::string dump_reminders(const std::vector<ReminderEditItem>& items) {
    YAML::Node node(YAML::NodeType::Sequence);
    for (const auto& value : items) {
        YAML::Node item;
        item["id"] = value.id.empty() ? nuski::core::uuidV4() : value.id;
        item["minutes_before"] = std::max(0, value.minutes_before);
        node.push_back(item);
    }
    return YAML::Dump(node);
}

void copy_unknown_reminder_fields(const YAML::Node& prior, YAML::Node& item) {
    for (const auto& entry : prior) {
        const auto key = entry.first.as<std::string>();
        if (key != "id" && key != "minutes_before") {
            item[key] = entry.second;
        }
    }
}

void merge_matching_prior_reminder(const YAML::Node& old_seq, YAML::Node& item) {
    const auto item_id = read_yaml_field<std::string>(item, "id", {});
    for (const auto& prior : old_seq) {
        if (!prior.IsMap()) {
            continue;
        }
        if (read_yaml_field<std::string>(prior, "id", {}) == item_id) {
            copy_unknown_reminder_fields(prior, item);
        }
    }
}

template <std::size_t N>
std::size_t index_of_value(const std::array<std::string_view, N>& values, std::string_view target) {
    for (std::size_t i = 0; i < N; ++i) {
        if (values[i] == target) {
            return i;
        }
    }
    return 0;
}

template <class WidgetT>
WidgetT& add_form_row(nuski::ui::FlexBox& parent, std::string label_text,
                      std::unique_ptr<WidgetT> control) {
    auto& row = parent.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 10.f);
    row.align = nuski::ui::Align::Center;
    auto& label = row.emplace<nuski::ui::Label>(std::move(label_text), 14.f, false);
    label.preferred.width = 120.f;
    label.flexShrink = 0.f;
    control->flexGrow = 1.f;
    return static_cast<WidgetT&>(row.add(std::move(control)));
}

std::vector<std::string> month_option_strings() {
    std::vector<std::string> result;
    result.reserve(kMonthOptions.size());
    for (const auto name : kMonthOptions) {
        result.emplace_back(name);
    }
    return result;
}

}  // namespace

RecurrenceEditState parse_recurrence_edit_state(const std::string& yaml) {
    RecurrenceEditState value;
    const auto loaded = load_yaml(yaml);
    if (!loaded || !loaded->IsMap()) {
        return value;
    }
    const auto& node = *loaded;
    value.enabled = read_yaml_field<bool>(node, "enabled", false);
    value.mode = read_yaml_field<std::string>(node, "mode", "fixed_calendar");
    value.interval = std::max(1, read_yaml_field<int>(node, "interval", 1));
    value.unit = read_yaml_field<std::string>(node, "unit", "days");
    value.month_day = read_yaml_field<int>(node, "month_day", 0);
    value.month = read_yaml_field<int>(node, "month", 0);
    value.reset_checklist = read_yaml_field<bool>(node, "reset_checklist", true);
    const auto weekdays = node["weekdays"];
    if (weekdays && weekdays.IsSequence()) {
        for (const auto& day : weekdays) {
            try {
                value.weekdays.push_back(day.as<int>());
            } catch (const YAML::Exception&) {
            }
        }
    }
    return value;
}

std::string apply_recurrence_edit(const std::string& original_yaml,
                                  const RecurrenceEditState& state) {
    const auto replacement = dump_recurrence(state);
    const auto old = load_yaml(original_yaml);
    const auto next = load_yaml(replacement);
    if (!old || !next || !old->IsMap() || !next->IsMap()) {
        return replacement;
    }
    auto result = YAML::Clone(*old);
    for (const auto key : kKnownRecurrenceKeys) {
        result.remove(std::string(key));
    }
    for (const auto& entry : *next) {
        result[entry.first.as<std::string>()] = entry.second;
    }
    return YAML::Dump(result);
}

std::vector<ReminderEditItem> parse_reminder_edit_items(const std::string& yaml) {
    std::vector<ReminderEditItem> values;
    const auto loaded = load_yaml(yaml);
    if (!loaded || !loaded->IsSequence()) {
        return values;
    }
    for (const auto& node : *loaded) {
        if (!node.IsMap() || !node["minutes_before"]) {
            continue;
        }
        const auto id = read_yaml_field<std::string>(node, "id", {});
        const int minutes = std::max(0, read_yaml_field<int>(node, "minutes_before", 0));
        values.push_back({id, minutes});
    }
    return values;
}

std::string apply_reminders_edit(const std::string& original_yaml,
                                 const std::vector<ReminderEditItem>& items) {
    const auto replacement = dump_reminders(items);
    const auto old = load_yaml(original_yaml);
    auto next = load_yaml(replacement);
    if (!old || !next || !old->IsSequence() || !next->IsSequence()) {
        return replacement;
    }
    for (auto item : *next) {
        merge_matching_prior_reminder(*old, item);
    }
    return YAML::Dump(*next);
}

bool recurrence_enabled(const std::string& yaml) {
    return parse_recurrence_edit_state(yaml).enabled;
}

std::string recurrence_summary(const std::string& yaml) {
    const auto value = parse_recurrence_edit_state(yaml);
    if (!value.enabled) {
        return "Does not repeat";
    }
    const std::string prefix =
        value.mode == "after_completion" ? "After completion: every " : "Every ";
    const std::string cadence =
        value.interval == 1
            ? unit_label(value.unit, 1)
            : std::to_string(value.interval) + " " + unit_label(value.unit, value.interval);
    std::string summary = prefix + cadence;
    if (value.unit == "weeks" && !value.weekdays.empty()) {
        summary += " on " + weekday_summary(value.weekdays);
    }
    if (value.unit == "months" && value.month_day > 0) {
        summary += " on day " + std::to_string(value.month_day);
    }
    if (value.unit == "years" && value.month > 0 && value.month_day > 0) {
        summary += " on " + std::to_string(value.month) + "/" + std::to_string(value.month_day);
    }
    return summary;
}

std::string reminders_summary(const std::string& yaml) {
    const auto values = parse_reminder_edit_items(yaml);
    if (values.empty()) {
        return "No reminders";
    }
    if (values.size() == 1) {
        return reminder_offset_label(values.front().minutes_before);
    }
    return std::to_string(values.size()) + " reminders";
}

RecurrenceEditorDialog::RecurrenceEditorDialog(std::string original_yaml, CivilDate due_date)
    : ModalDialog("Task recurrence"),
      original_yaml_(std::move(original_yaml)),
      due_date_(due_date) {
    preferred.width = 480.f;
    const auto initial = parse_recurrence_edit_state(original_yaml_);
    build_form(initial);
    build_weekdays(initial);
    build_footer(initial);
    sync_validation_warning();
}

void RecurrenceEditorDialog::build_form(const RecurrenceEditState& initial) {
    enabled_ = &body.emplace<nuski::ui::CheckBox>("Repeat this task", initial.enabled);
    enabled_->semanticId = "recurrence_editor/enabled";
    keep(enabled_->toggled.connect(nuski::WeakRef<RecurrenceEditorDialog>(*this),
                                         [](RecurrenceEditorDialog& dialog, bool) {
                                             dialog.sync_validation_warning();
                                         }));

    auto mode = std::make_unique<nuski::ui::ComboBox>(
        std::vector<std::string>{"On a fixed calendar", "After completion"},
        index_of_value(kModeValues, initial.mode));
    mode->semanticId = "recurrence_editor/mode";
    mode_combo_ = &add_form_row(body, "Schedule", std::move(mode));

    auto interval = std::make_unique<nuski::ui::SpinBox>(1.0, 999.0, double(initial.interval), 1.0, 0);
    interval->semanticId = "recurrence_editor/interval";
    interval_spin_ = &add_form_row(body, "Every", std::move(interval));

    auto unit = std::make_unique<nuski::ui::ComboBox>(
        std::vector<std::string>{"Days", "Weeks", "Months", "Years"},
        index_of_value(kUnitValues, initial.unit));
    unit->semanticId = "recurrence_editor/unit";
    unit_combo_ = &add_form_row(body, "Unit", std::move(unit));

    auto month_day = std::make_unique<nuski::ui::SpinBox>(
        0.0, 31.0, double(std::clamp(initial.month_day, 0, 31)), 1.0, 0);
    month_day->semanticId = "recurrence_editor/month_day";
    month_day->tooltip = "0 uses the task due date";
    month_day_spin_ = &add_form_row(body, "Day of month", std::move(month_day));

    const auto month_idx = static_cast<std::size_t>(std::clamp(initial.month, 0, 12));
    auto month = std::make_unique<nuski::ui::ComboBox>(month_option_strings(), month_idx);
    month->semanticId = "recurrence_editor/month";
    month_combo_ = &add_form_row(body, "Month", std::move(month));
}

void RecurrenceEditorDialog::build_weekdays(const RecurrenceEditState& initial) {
    body.emplace<nuski::ui::Label>("Repeat on (weekly schedules)", 13.f, true);
    auto& row = body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 4.f);
    row.wrap = true;
    for (std::size_t i = 0; i < weekday_checks_.size(); ++i) {
        const int iso_day = static_cast<int>(i + 1);
        const bool checked =
            std::find(initial.weekdays.begin(), initial.weekdays.end(), iso_day) !=
            initial.weekdays.end();
        auto& box = row.emplace<nuski::ui::CheckBox>(std::string(kWeekdayNames[i]), checked);
        box.semanticId = "recurrence_editor/weekday_" + std::to_string(iso_day);
        weekday_checks_[i] = &box;
    }
}

void RecurrenceEditorDialog::build_footer(const RecurrenceEditState& initial) {
    reset_check_ = &body.emplace<nuski::ui::CheckBox>(
        "Reset completed Markdown checklist items for the next occurrence", initial.reset_checklist);
    reset_check_->semanticId = "recurrence_editor/reset_checklist";

    const std::string note_text = due_date_.valid()
                                      ? "Current due date: " + due_date_.format_iso_date()
                                      : "Set a due date before enabling recurrence.";
    auto& due_note = body.emplace<nuski::ui::Label>(note_text, 13.f, true);
    due_note.wordWrap = true;
    due_note.semanticId = "recurrence_editor/due_note";

    validation_warning_ = &body.emplace<nuski::ui::StatusPill>(
        "Set a valid due date before enabling recurrence.", nuski::ui::StatusPill::Tone::Warning);
    validation_warning_->semanticId = "recurrence_editor/validation_warning";
    validation_warning_->visible = false;

    auto& cancel = buttonBar.emplace<nuski::ui::Button>("Cancel", nuski::ui::ButtonVariant::Ghost);
    cancel.semanticId = "recurrence_editor/cancel";
    keep(cancel.clicked.connect(nuski::WeakRef<RecurrenceEditorDialog>(*this),
                                &RecurrenceEditorDialog::reject));

    auto& ok = buttonBar.emplace<nuski::ui::Button>("OK", nuski::ui::ButtonVariant::Primary);
    ok.semanticId = "recurrence_editor/ok";
    keep(ok.clicked.connect(nuski::WeakRef<RecurrenceEditorDialog>(*this),
                            &RecurrenceEditorDialog::try_save));
}

void RecurrenceEditorDialog::sync_validation_warning() {
    if (validation_warning_ == nullptr || enabled_ == nullptr) {
        return;
    }
    validation_warning_->visible = enabled_->states.checked && !due_date_.valid();
}

RecurrenceEditState RecurrenceEditorDialog::current_state() const {
    RecurrenceEditState state;
    state.enabled = enabled_->states.checked;
    state.mode = std::string(kModeValues[std::min(mode_combo_->currentIndex(), kModeValues.size() - 1)]);
    state.interval = std::max(1, static_cast<int>(std::llround(interval_spin_->value())));
    state.unit = std::string(kUnitValues[std::min(unit_combo_->currentIndex(), kUnitValues.size() - 1)]);
    state.month_day = std::clamp(static_cast<int>(std::llround(month_day_spin_->value())), 0, 31);
    state.month = std::clamp(static_cast<int>(month_combo_->currentIndex()), 0, 12);
    state.reset_checklist = reset_check_->states.checked;
    for (std::size_t i = 0; i < weekday_checks_.size(); ++i) {
        if (weekday_checks_[i]->states.checked) {
            state.weekdays.push_back(static_cast<int>(i + 1));
        }
    }
    return state;
}

void RecurrenceEditorDialog::try_save() {
    const auto state = current_state();
    if (state.enabled && !due_date_.valid()) {
        if (validation_warning_ != nullptr) {
            validation_warning_->visible = true;
        }
        return;
    }
    if (validation_warning_ != nullptr) {
        validation_warning_->visible = false;
    }
    const auto updated = apply_recurrence_edit(original_yaml_, state);
    saved.emit(updated);
    accept();
}

bool RecurrenceEditorDialog::onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) {
    if (!event.pressed) return false;
    if (event.key == nuski::window::Key::Return) {
        try_save();
        return true;
    }
    return ModalDialog::onKey(event, ctx);
}

RemindersEditorDialog::RemindersEditorDialog(std::string original_yaml)
    : ModalDialog("Task reminders"),
      original_yaml_(std::move(original_yaml)),
      items_(parse_reminder_edit_items(original_yaml_)) {
    preferred.width = 480.f;
    build_body();
    build_buttons();
    rebuild_rows();
}

void RemindersEditorDialog::build_body() {
    auto& intro = body.emplace<nuski::ui::Label>(
        "TodoBench sends these reminders relative to 09:00 on the task due date.", 13.f, true);
    intro.wordWrap = true;

    auto& scroll = body.emplace<nuski::ui::ScrollArea>();
    scroll.preferred.height = 180.f;
    scroll.minSize = {0.f, 120.f};
    scroll.flexGrow = 1.f;
    rows_box_ = &scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 6.f, 4.f);

    auto& actions = body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
    auto& add_btn = actions.emplace<nuski::ui::Button>("Add...", nuski::ui::ButtonVariant::Tonal);
    add_btn.semanticId = "reminders_editor/add";
    keep(add_btn.clicked.connect(nuski::WeakRef<RemindersEditorDialog>(*this),
                                 [](RemindersEditorDialog& dialog) { dialog.add_reminder(60); }));

    remove_button_ = &actions.emplace<nuski::ui::Button>("Remove", nuski::ui::ButtonVariant::Ghost);
    remove_button_->semanticId = "reminders_editor/remove";
    keep(remove_button_->clicked.connect(nuski::WeakRef<RemindersEditorDialog>(*this),
                                         &RemindersEditorDialog::remove_selected_reminder));
}

void RemindersEditorDialog::build_buttons() {
    auto& cancel = buttonBar.emplace<nuski::ui::Button>("Cancel", nuski::ui::ButtonVariant::Ghost);
    cancel.semanticId = "reminders_editor/cancel";
    keep(cancel.clicked.connect(nuski::WeakRef<RemindersEditorDialog>(*this),
                                &RemindersEditorDialog::reject));

    auto& ok = buttonBar.emplace<nuski::ui::Button>("OK", nuski::ui::ButtonVariant::Primary);
    ok.semanticId = "reminders_editor/ok";
    keep(ok.clicked.connect(nuski::WeakRef<RemindersEditorDialog>(*this),
                            &RemindersEditorDialog::try_save));
}

void RemindersEditorDialog::rebuild_rows() {
    row_connections_.clear();
    while (!rows_box_->children().empty()) {
        rows_box_->take(*rows_box_->children().back());
    }
    row_buttons_.clear();
    if (items_.empty()) {
        selected_index_ = 0;
        rows_box_->emplace<nuski::ui::Label>("No reminders", 13.f, true);
        remove_button_->states.enabled = false;
        return;
    }
    selected_index_ = std::min(selected_index_, items_.size() - 1);
    remove_button_->states.enabled = true;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        auto& row = rows_box_->emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
        row.align = nuski::ui::Align::Center;

        auto& label_btn = row.emplace<nuski::ui::Button>(
            reminder_offset_label(items_[i].minutes_before), nuski::ui::ButtonVariant::Ghost);
        label_btn.centered = false;
        label_btn.flexGrow = 1.f;
        label_btn.states.selected = (i == selected_index_);
        label_btn.semanticId = "reminders_editor/row_" + std::to_string(i);
        row_buttons_.push_back(&label_btn);
        row_connections_.push_back(label_btn.clicked.connect(
            nuski::WeakRef<RemindersEditorDialog>(*this),
            [i](RemindersEditorDialog& dialog) { dialog.select_row(i); }));

        auto& spin = row.emplace<nuski::ui::SpinBox>(
            0.0, 525600.0, double(std::clamp(items_[i].minutes_before, 0, 525600)), 10.0, 0);
        spin.preferred.width = 132.f;
        spin.flexShrink = 0.f;
        spin.semanticId = "reminders_editor/minutes_" + std::to_string(i);
        row_connections_.push_back(spin.valueChanged.connect(
            nuski::WeakRef<RemindersEditorDialog>(*this),
            [i](RemindersEditorDialog& dialog, double value) {
                if (i >= dialog.items_.size()) {
                    return;
                }
                const int minutes = std::max(0, static_cast<int>(std::llround(value)));
                dialog.items_[i].minutes_before = minutes;
                if (i < dialog.row_buttons_.size()) {
                    dialog.row_buttons_[i]->accessibleName = reminder_offset_label(minutes);
                }
            }));
    }
}

void RemindersEditorDialog::select_row(std::size_t index) {
    if (index >= row_buttons_.size()) {
        return;
    }
    selected_index_ = index;
    for (std::size_t i = 0; i < row_buttons_.size(); ++i) {
        row_buttons_[i]->states.selected = (i == selected_index_);
    }
}

void RemindersEditorDialog::add_reminder(int minutes_before) {
    items_.push_back({{}, std::max(0, minutes_before)});
    selected_index_ = items_.size() - 1;
    rebuild_rows();
}

void RemindersEditorDialog::remove_selected_reminder() {
    if (items_.empty() || selected_index_ >= items_.size()) {
        return;
    }
    items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(selected_index_));
    if (!items_.empty() && selected_index_ >= items_.size()) {
        selected_index_ = items_.size() - 1;
    }
    rebuild_rows();
}

void RemindersEditorDialog::try_save() {
    const auto updated = apply_reminders_edit(original_yaml_, items_);
    saved.emit(updated);
    accept();
}

bool RemindersEditorDialog::onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) {
    if (!event.pressed) return false;
    if (event.key == nuski::window::Key::Return) {
        try_save();
        return true;
    }
    return ModalDialog::onKey(event, ctx);
}

RecurrenceEditorDialog& open_recurrence_editor(nuski::ui::OverlayStack& overlays,
                                               nuski::ui::UiContext& ctx,
                                               std::string yaml,
                                               CivilDate due_date,
                                               std::function<void(std::string)> on_saved) {
    auto dialog = std::make_unique<RecurrenceEditorDialog>(std::move(yaml), due_date);
    dialog->semanticId = "recurrence_editor";
    auto& ref = static_cast<RecurrenceEditorDialog&>(overlays.push(std::move(dialog), ctx));
    if (on_saved) {
        ref.keep(ref.saved.connect(std::move(on_saved)));
    }
    return ref;
}

RemindersEditorDialog& open_reminders_editor(nuski::ui::OverlayStack& overlays,
                                             nuski::ui::UiContext& ctx,
                                             std::string yaml,
                                             std::function<void(std::string)> on_saved) {
    auto dialog = std::make_unique<RemindersEditorDialog>(std::move(yaml));
    dialog->semanticId = "reminders_editor";
    auto& ref = static_cast<RemindersEditorDialog&>(overlays.push(std::move(dialog), ctx));
    if (on_saved) {
        ref.keep(ref.saved.connect(std::move(on_saved)));
    }
    return ref;
}

}  // namespace todobench
