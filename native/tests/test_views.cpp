// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/formatting_rules.h"
#include "domain/keyboard_bindings.h"
#include "domain/task_sort.h"
#include "domain/time_types.h"
#include "storage/settings_codec.h"
#include "tb_test.h"

#include <nuski/core/json.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace todobench;

namespace {
bool write_text(const std::filesystem::path& path, std::string_view content) {
    std::ofstream output(path, std::ios::binary);
    if (!output) return false;
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    return static_cast<bool>(output);
}

std::optional<std::string> read_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    return std::string{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

const nuski::core::JsonValue* json_field(const nuski::core::JsonValue* value, std::string_view key) {
    if (!value) return nullptr;
    const auto* object = value->getIf<nuski::core::JsonValue::Object>();
    if (!object) return nullptr;
    const auto it = object->find(std::string(key));
    return it == object->end() ? nullptr : &it->second;
}

const nuski::core::JsonValue* json_index(const nuski::core::JsonValue* value, std::size_t index) {
    if (!value) return nullptr;
    const auto* array = value->getIf<nuski::core::JsonValue::Array>();
    if (!array || index >= array->size()) return nullptr;
    return &(*array)[index];
}
}  // namespace

TB_TEST(settingsRoundTripSavedViews) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.workspace_name = "Views";
    settings.saved_views = {{"Open work", "status:todo project:work", TaskSort::Priority},
                            {"Everything", "", TaskSort::Updated}};
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto restored = std::get<Settings>(loaded);
    TB_COMPARE(restored.saved_views.size(), std::size_t(2));
    TB_COMPARE(restored.saved_views[0].name, "Open work");
    TB_COMPARE(restored.saved_views[0].filter_expression, "status:todo project:work");
    TB_COMPARE(restored.saved_views[0].sort, TaskSort::Priority);
    TB_COMPARE(restored.saved_views[1].sort, TaskSort::Updated);
}

TB_TEST(settingsRoundTripOpenViewTabs) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.open_view_tabs = {{"Release view", "project:work status:todo", TaskSort::Due,
                                "123e4567-e89b-12d3-a456-426614174000", 37, false}};
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& restored = std::get<Settings>(loaded);
    TB_COMPARE(restored.open_view_tabs.size(), std::size_t(1));
    const auto& tab = restored.open_view_tabs[0];
    TB_COMPARE(tab.name, "Release view");
    TB_COMPARE(tab.filter_expression, "project:work status:todo");
    TB_COMPARE(tab.sort, TaskSort::Due);
    TB_COMPARE(tab.selected_task_id, "123e4567-e89b-12d3-a456-426614174000");
    TB_COMPARE(tab.scroll_value, 37);
    TB_VERIFY(!tab.all_tasks);
}

TB_TEST(missingViewPreferencesUseDefaults) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "settings.json";
    TB_VERIFY(write_text(
        path, R"({"schema_version":1,"saved_views":[{"name":"Legacy","sort":"manual"}],"open_view_tabs":[{"name":"Legacy"}]})"));
    const auto loaded = load_settings(path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& settings = std::get<Settings>(loaded);
    TB_VERIFY(settings.details_visible);
    TB_COMPARE(settings.details_pane_width, 600);
    TB_COMPARE(settings.saved_views.size(), std::size_t(1));
    TB_COMPARE(settings.saved_views[0].layout, "list");
    TB_VERIFY(settings.saved_views[0].hidden_columns.empty());
    TB_VERIFY(settings.saved_views[0].expanded_task_ids.empty());
    TB_VERIFY(!settings.saved_views[0].expansion_initialized);
    TB_COMPARE(settings.open_view_tabs.size(), std::size_t(1));
    TB_COMPARE(settings.open_view_tabs[0].layout, "list");
    TB_VERIFY(!settings.open_view_tabs[0].expansion_initialized);
}

TB_TEST(viewPreferencesRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.details_visible = false;
    settings.details_pane_width = 840;
    SavedView saved;
    saved.name = "Table view";
    saved.layout = "table";
    saved.hidden_columns = {1, 3, 5};
    saved.expanded_task_ids = {"parent", "child"};
    saved.expansion_initialized = true;
    settings.saved_views = {saved};
    OpenViewTab tab;
    tab.name = "Open table";
    tab.layout = "table";
    tab.hidden_columns = {2, 4};
    tab.expanded_task_ids = {"parent"};
    tab.expansion_initialized = true;
    settings.open_view_tabs = {tab};
    std::string error;
    const auto path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(path, settings, error));
    const auto loaded = load_settings(path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& restored = std::get<Settings>(loaded);
    const std::vector<int> expected_saved_hidden{1, 3, 5};
    const std::vector<std::string> expected_saved_expanded{"parent", "child"};
    const std::vector<int> expected_tab_hidden{2, 4};
    const std::vector<std::string> expected_tab_expanded{"parent"};
    TB_VERIFY(!restored.details_visible);
    TB_COMPARE(restored.details_pane_width, 840);
    TB_COMPARE(restored.saved_views.size(), std::size_t(1));
    TB_COMPARE(restored.saved_views[0].layout, "table");
    TB_COMPARE(restored.saved_views[0].hidden_columns, expected_saved_hidden);
    TB_COMPARE(restored.saved_views[0].expanded_task_ids, expected_saved_expanded);
    TB_VERIFY(restored.saved_views[0].expansion_initialized);
    TB_COMPARE(restored.open_view_tabs.size(), std::size_t(1));
    TB_COMPARE(restored.open_view_tabs[0].layout, "table");
    TB_COMPARE(restored.open_view_tabs[0].hidden_columns, expected_tab_hidden);
    TB_COMPARE(restored.open_view_tabs[0].expanded_task_ids, expected_tab_expanded);
    TB_VERIFY(restored.open_view_tabs[0].expansion_initialized);
}

TB_TEST(savedViewEmptyExpansionStateRoundTrips) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "settings.json";
    TB_VERIFY(write_text(path, R"({"schema_version":1,"saved_views":[{"name":"Collapsed","expanded_task_ids":[]}]})"));
    const auto loaded = load_settings(path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& settings = std::get<Settings>(loaded);
    TB_COMPARE(settings.saved_views.size(), std::size_t(1));
    TB_VERIFY(settings.saved_views[0].expanded_task_ids.empty());
    TB_VERIFY(settings.saved_views[0].expansion_initialized);
}

TB_TEST(invalidViewPreferencesUseSafeDefaults) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "settings.json";
    TB_VERIFY(write_text(
        path,
        R"({"schema_version":1,"details_pane_width":100,"saved_views":[{"name":"Bad","layout":"grid","hidden_columns":[0,1,1,2.5,6,"3"]}],"open_view_tabs":[{"name":"Bad","layout":"kanban","hidden_columns":[-1,5,9]}]})"));
    const auto loaded = load_settings(path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& settings = std::get<Settings>(loaded);
    const std::vector<int> expected_saved_hidden{1};
    const std::vector<int> expected_tab_hidden{5};
    TB_COMPARE(settings.details_pane_width, 360);
    TB_COMPARE(settings.saved_views.size(), std::size_t(1));
    TB_COMPARE(settings.saved_views[0].layout, "list");
    TB_COMPARE(settings.saved_views[0].hidden_columns, expected_saved_hidden);
    TB_COMPARE(settings.open_view_tabs.size(), std::size_t(1));
    TB_COMPARE(settings.open_view_tabs[0].layout, "list");
    TB_COMPARE(settings.open_view_tabs[0].hidden_columns, expected_tab_hidden);
}

TB_TEST(viewPreferenceExtensionsSurviveEdits) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto path = temporary.path() / "settings.json";
    TB_VERIFY(write_text(
        path,
        R"({"schema_version":1,"x-settings":{"keep":[1,true]},"saved_views":[{"name":"View","sort":"manual","x-view":{"keep":"saved"}}],"open_view_tabs":[{"name":"Tab","x-tab":{"keep":"tab"}}]})"));
    auto loaded = load_settings(path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    auto settings = std::get<Settings>(std::move(loaded));
    settings.workspace_name = "Edited";
    settings.saved_views[0].layout = "table";
    settings.open_view_tabs[0].expansion_initialized = true;
    std::string error;
    TB_VERIFY(save_settings(path, settings, error));
    const auto bytes = read_text(path);
    TB_VERIFY(bytes.has_value());
    nuski::core::ParseError parse_error;
    const auto parsed = nuski::core::JsonValue::parse(*bytes, &parse_error);
    TB_VERIFY(parsed.has_value());
    const auto* keep_flag = json_index(json_field(json_field(&*parsed, "x-settings"), "keep"), 1);
    TB_VERIFY(keep_flag != nullptr);
    const auto* keep_bool = keep_flag->getIf<bool>();
    TB_VERIFY(keep_bool != nullptr);
    TB_VERIFY(*keep_bool);
    const auto* view_keep =
        json_field(json_field(json_index(json_field(&*parsed, "saved_views"), 0), "x-view"), "keep");
    TB_VERIFY(view_keep != nullptr);
    const auto* view_keep_str = view_keep->getIf<std::string>();
    TB_VERIFY(view_keep_str != nullptr);
    TB_COMPARE(*view_keep_str, "saved");
    const auto* tab_keep =
        json_field(json_field(json_index(json_field(&*parsed, "open_view_tabs"), 0), "x-tab"), "keep");
    TB_VERIFY(tab_keep != nullptr);
    const auto* tab_keep_str = tab_keep->getIf<std::string>();
    TB_VERIFY(tab_keep_str != nullptr);
    TB_COMPARE(*tab_keep_str, "tab");
}

TB_TEST(appearanceSettingsRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.theme = "dark";
    settings.density = "compact";
    settings.window_width = 1440;
    settings.window_height = 900;
    settings.task_pane_width = 560;
    settings.toolbar_visible = false;
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& restored = std::get<Settings>(loaded);
    TB_COMPARE(restored.theme, "dark");
    TB_COMPARE(restored.density, "compact");
    TB_COMPARE(restored.window_width, 1440);
    TB_COMPARE(restored.window_height, 900);
    TB_COMPARE(restored.task_pane_width, 560);
    TB_VERIFY(!restored.toolbar_visible);
}

TB_TEST(activeViewTabRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.active_view_tab = 2;
    settings.open_view_tabs = {{"First", {}, TaskSort::Manual, {}, 0, false},
                               {"Second", {}, TaskSort::Title, {}, 0, false}};
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    TB_COMPARE(std::get<Settings>(loaded).active_view_tab, 2);
}

TB_TEST(keyboardPresetsHaveNoConflicts) {
    TB_VERIFY(find_binding_conflicts(browser_bindings()).empty());
    TB_VERIFY(find_binding_conflicts(total_commander_bindings()).empty());
    TB_VERIFY(browser_bindings().size() >= 9);
    TB_VERIFY(total_commander_bindings().size() >= 9);
}

TB_TEST(customKeyboardConflictsAreReported) {
    const auto conflicts = find_binding_conflicts({{"task.create", "Ctrl+N", "task_list"},
                                                   {"task.rename", "Ctrl+N", "task_list"}});
    TB_COMPARE(conflicts.size(), std::size_t(1));
    TB_COMPARE(conflicts[0].shortcut, "Ctrl+N");
    TB_COMPARE(conflicts[0].command_ids.size(), std::size_t(2));
}

TB_TEST(deliveredReminderKeysRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.delivered_reminder_keys = {"task:occurrence:morning", "task:occurrence:due"};
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    TB_COMPARE(std::get<Settings>(loaded).delivered_reminder_keys.size(), std::size_t(2));
    TB_COMPARE(std::get<Settings>(loaded).delivered_reminder_keys[1], "task:occurrence:due");
}

TB_TEST(tagsKeyboardOverridesAndSnoozesRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.tag_colors["release"] = "#ff9900";
    settings.keyboard_overrides = {{"task.create", "Alt+N", "task_list"}};
    settings.snoozed_reminder_until["task:occurrence:reminder"] = "2026-09-05T10:00:00.000Z";
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto restored = std::get<Settings>(loaded);
    TB_COMPARE(restored.tag_colors.at("release"), "#ff9900");
    TB_COMPARE(restored.keyboard_overrides.size(), std::size_t(1));
    TB_COMPARE(restored.keyboard_overrides[0].shortcut, "Alt+N");
    TB_COMPARE(restored.snoozed_reminder_until.at("task:occurrence:reminder"), "2026-09-05T10:00:00.000Z");
}

TB_TEST(projectIconsRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    settings.project_icons["123e4567-e89b-12d3-a456-426614174001"] = "icons/work.svg";
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    TB_COMPARE(std::get<Settings>(loaded).project_icons.at("123e4567-e89b-12d3-a456-426614174001"), "icons/work.svg");
}

TB_TEST(titleSortUsesStableIdTieBreaker) {
    TaskRecord first;
    first.id = "b";
    first.title = "Same";
    TaskRecord second;
    second.id = "a";
    second.title = "Same";
    const auto sorted = sort_tasks({first, second}, TaskSort::Title);
    TB_COMPARE(sorted[0].id, "a");
    TB_COMPARE(sorted[1].id, "b");
}

TB_TEST(formattingRulesUseFirstPropertyOwner) {
    TaskRecord task;
    task.id = "done-task";
    task.title = "Ship release";
    task.status = TaskStatus::Done;
    task.priority = Priority::Urgent;
    FormattingRule first;
    first.name = "First";
    first.status = TaskStatus::Done;
    first.appearance.foreground = "#111111";
    first.appearance.bold = false;
    FormattingRule second;
    second.name = "Second";
    second.status = TaskStatus::Done;
    second.appearance.foreground = "#222222";
    second.appearance.bold = true;
    const auto appearance = evaluate_formatting_rules(task, {first, second}, CivilDate{2026, 9, 4});
    TB_COMPARE(appearance.foreground, std::optional<std::string>("#111111"));
    TB_COMPARE(appearance.bold, std::optional<bool>(false));
}

TB_TEST(formattingRulesRoundTrip) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    Settings settings;
    FormattingRule rule;
    rule.name = "Urgent release";
    rule.enabled = false;
    rule.tag = "release";
    rule.priority = Priority::Urgent;
    rule.appearance.foreground = "#aa0000";
    rule.appearance.italic = true;
    settings.formatting_rules = {rule};
    std::string error;
    const auto settings_path = temporary.path() / "settings.json";
    TB_VERIFY(save_settings(settings_path, settings, error));
    const auto loaded = load_settings(settings_path);
    TB_VERIFY(std::holds_alternative<Settings>(loaded));
    const auto& restored = std::get<Settings>(loaded);
    TB_COMPARE(restored.formatting_rules.size(), std::size_t(1));
    const auto& restored_rule = restored.formatting_rules[0];
    TB_COMPARE(restored_rule.name, "Urgent release");
    TB_VERIFY(!restored_rule.enabled);
    TB_VERIFY(restored_rule.priority == Priority::Urgent);
    TB_COMPARE(restored_rule.appearance.foreground, std::optional<std::string>("#aa0000"));
    TB_COMPARE(restored_rule.appearance.italic, std::optional<bool>(true));
}

TB_TEST(prioritySortPlacesUrgentFirst) {
    TaskRecord normal;
    normal.id = "normal";
    normal.priority = Priority::Normal;
    TaskRecord urgent;
    urgent.id = "urgent";
    urgent.priority = Priority::Urgent;
    const auto sorted = sort_tasks({normal, urgent}, TaskSort::Priority);
    TB_COMPARE(sorted.front().id, "urgent");
}

TB_TEST_MAIN()
