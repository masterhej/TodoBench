// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/task_schedule_editor.h"
#include <nuski/agent/test_harness.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/text_controls.h>
using namespace todobench;
namespace ui = nuski::ui;
using nuski::agent::AgentHarness;

static nuski::gfx::FontFace load_test_font() {
    auto font = nuski::gfx::defaultSystemFont();
    TB_VERIFY(font);
    return nuski::gfx::FontFace::loadFile(font->path, font->face_index).value();
}

template <typename T = ui::Widget> T& control(ui::Widget& root, std::string_view id) {
    auto* result = dynamic_cast<T*>(root.find(id));
    TB_VERIFY2(result, id);
    return *result;
}

TB_TEST(summarizesRecurrenceRules) {
    const std::string weekly =
        "enabled: true\nmode: fixed_calendar\ninterval: 2\nunit: weeks\nweekdays: [1, 5]\n";
    TB_COMPARE(recurrence_summary(weekly), std::string("Every 2 weeks on Mon, Fri"));
    const std::string completion = "enabled: true\nmode: after_completion\ninterval: 1\nunit: days\n";
    TB_COMPARE(recurrence_summary(completion), std::string("After completion: every day"));
}

TB_TEST(summarizesReminderOffsets) {
    TB_COMPARE(reminders_summary("[{id: due, minutes_before: 0}]"), std::string("At the due time"));
    TB_COMPARE(reminders_summary("[{id: hour, minutes_before: 60}]"), std::string("1 hour before"));
    TB_COMPARE(reminders_summary("[{id: hour, minutes_before: 60}, {id: day, minutes_before: 1440}]"),
               std::string("2 reminders"));
}

TB_TEST(malformedMetadataFailsClosed) {
    TB_COMPARE(recurrence_summary("not: [valid"), std::string("Does not repeat"));
    TB_COMPARE(reminders_summary("not: [valid"), std::string("No reminders"));
}

TB_TEST(recurrenceEditsKeepExtensions) {
    const std::string original =
        "enabled: true\nunit: weeks\nweekdays: [1, 5]\ninterval: 2\nextension: {vendor: keep}";
    auto state = parse_recurrence_edit_state(original);
    TB_VERIFY(state.enabled);
    TB_COMPARE(state.weekdays, (std::vector<int>{1, 5}));
    TB_COMPARE(state.interval, 2);
    state.interval = 3;
    auto yaml = apply_recurrence_edit(original, state);
    TB_COMPARE(recurrence_summary(yaml), "Every 3 weeks on Mon, Fri");
    TB_VERIFY(yaml.find("vendor: keep") != std::string::npos);
}
TB_TEST(reminderEditsKeepExtensionsById) {
    const std::string original =
        "[{id: a, minutes_before: 60, vendor: keep}, {id: b, minutes_before: 0, vendor: remove}]";
    auto items = parse_reminder_edit_items(original);
    TB_COMPARE(items.size(), 2u);
    TB_COMPARE(items.front().minutes_before, 60);
    items.pop_back();
    items.front().minutes_before = 1440;
    auto yaml = apply_reminders_edit(original, items);
    TB_COMPARE(parse_reminder_edit_items(yaml).at(0).id, "a");
    TB_COMPARE(reminders_summary(yaml), "1 day before");
    TB_VERIFY(yaml.find("vendor: keep") != std::string::npos);
    TB_VERIFY(yaml.find("remove") == std::string::npos);
}
static std::string save_dialog(auto& dialog) {
    std::vector<std::string> events;
    auto saved = dialog.saved.connect([&](std::string yaml) { events.push_back(yaml); });
    auto closed = dialog.finished.connect([&](bool ok) { events.push_back(ok ? "accepted" : "rejected"); });
    dialog.try_save();
    TB_COMPARE(events.size(), 2u);
    TB_COMPARE(events.back(), "accepted");
    return events.front();
}
TB_TEST(recurrenceValidationTracksEnabled) {
    AgentHarness host(std::make_unique<RecurrenceEditorDialog>("", CivilDate{}), load_test_font());
    host.settle();
    auto& dialog = dynamic_cast<RecurrenceEditorDialog&>(host.root());
    auto& enabled = control<ui::CheckBox>(dialog, "recurrence_editor/enabled");
    auto& warning = control(dialog, "recurrence_editor/validation_warning");
    tb::test::SignalRecorder<std::string> saved;
    auto slot = saved.connect(dialog.saved);
    TB_VERIFY(!warning.visible);
    enabled.setChecked(true);
    TB_VERIFY(warning.visible);
    dialog.try_save();
    TB_VERIFY(saved.empty());
    TB_VERIFY(dialog.visible);
    enabled.setChecked(false);
    TB_VERIFY(!warning.visible);
    enabled.setChecked(true);
    TB_VERIFY(warning.visible);
}
TB_TEST(dialogsEmitBeforeClose) {
    RecurrenceEditorDialog repeat("enabled: true\nunit: days", {2026, 10, 1});
    TB_VERIFY(recurrence_enabled(save_dialog(repeat)));
    RemindersEditorDialog reminders("[]");
    reminders.add_reminder(60);
    reminders.add_reminder(120);
    reminders.remove_selected_reminder();
    TB_COMPARE(reminders.items().size(), 1u);
    auto minutes = reminders.items().front().minutes_before;
    TB_COMPARE(parse_reminder_edit_items(save_dialog(reminders)).at(0).minutes_before, minutes);
}
TB_TEST_MAIN()
