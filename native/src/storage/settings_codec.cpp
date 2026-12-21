// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/settings_codec.h"
#include "storage/workspace_store.h"
#include "storage/conflict_copy.h"
#include <nuski/core/fs.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace todobench {
namespace {
using nuski::core::JsonValue;
using Object = JsonValue::Object;
using Array = JsonValue::Array;

const JsonValue& field(const Object& object, const auto& key) {
    static const JsonValue missing;
    const auto it = object.find(key);
    return it == object.end() ? missing : it->second;
}

template<class T>
const T& get_or_empty(const JsonValue& value) {
    static const T empty{};
    const auto* result = value.getIf<T>();
    return result ? *result : empty;
}

std::string string_field(const Object& object, const char* key, const char* fallback = "") {
    const auto* result = field(object, key).getIf<std::string>();
    return result ? *result : fallback;
}

bool bool_field(const Object& object, const char* key, bool fallback = false) {
    const auto* result = field(object, key).getIf<bool>();
    return result ? *result : fallback;
}

std::optional<int> exact_integer(const JsonValue& value) {
    if (const auto* integer = value.getIf<std::int64_t>()) {
        if (std::in_range<int>(*integer)) return static_cast<int>(*integer);
    }
    if (const auto* number = value.getIf<double>()) {
        if (*number >= std::numeric_limits<int>::min() && *number <= std::numeric_limits<int>::max() &&
            std::trunc(*number) == *number) return static_cast<int>(*number);
    }
    return std::nullopt;
}

int int_field(const Object& object, const char* key, int fallback = 0) {
    return exact_integer(field(object, key)).value_or(fallback);
}

std::variant<Object, SettingsError> read_object(const std::filesystem::path& path, std::string& bytes) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return SettingsError{"unable to open settings file"};
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    nuski::core::ParseError error;
    const nuski::core::JsonParseOptions options{.rejectDuplicateKeys = true, .maxDepth = 64};
    auto document = JsonValue::parse(bytes, options, &error);
    if (!document) return SettingsError{error.message};
    auto* object = document->getIf<Object>();
    if (!object) return SettingsError{"settings must be a JSON object"};
    return std::move(*object);
}

std::optional<TaskStatus> json_status(const Object& object, const char* key) {
    TaskStatus value;
    const auto text = string_field(object, key);
    return text.empty() || !parse_task_status(text, value) ? std::nullopt : std::optional<TaskStatus>(value);
}

std::optional<Priority> json_priority(const Object& object, const char* key) {
    Priority value;
    const auto text = string_field(object, key);
    return text.empty() || !parse_priority(text, value) ? std::nullopt : std::optional<Priority>(value);
}

std::string json_view_layout(const Object& object) {
    const auto layout = string_field(object, "layout", "list");
    return layout == "table" ? "table" : "list";
}

std::vector<int> json_hidden_columns(const Object& object) {
    std::vector<int> columns;
    for (const auto& value : get_or_empty<Array>(field(object, "hidden_columns"))) {
        const auto column = exact_integer(value);
        if (!column || *column < 1 || *column > 5) continue;
        if (std::find(columns.begin(), columns.end(), *column) == columns.end()) columns.push_back(*column);
    }
    return columns;
}

std::vector<std::string> json_expanded_task_ids(const Object& object) {
    std::vector<std::string> ids;
    for (const auto& value : get_or_empty<Array>(field(object, "expanded_task_ids"))) {
        const auto id = get_or_empty<std::string>(value);
        if (!id.empty()) ids.push_back(id);
    }
    return ids;
}

bool load_saved_views(const Array& values, std::vector<SavedView>& output, std::string& error) {
    for (const auto& value : values) {
        const auto& object = get_or_empty<Object>(value);
        SavedView view;
        view.name = string_field(object, "name");
        view.filter_expression = string_field(object, "filter_expression");
        if (!parse_task_sort(string_field(object, "sort", "manual"), view.sort)) {
            error = "invalid saved view sort";
            return false;
        }
        view.layout = json_view_layout(object);
        view.hidden_columns = json_hidden_columns(object);
        view.expanded_task_ids = json_expanded_task_ids(object);
        view.expansion_initialized = bool_field(object, "expansion_initialized", object.contains("expanded_task_ids"));
        if (!view.name.empty()) output.push_back(std::move(view));
    }
    return true;
}

bool load_open_view_tabs(const Array& values, std::vector<OpenViewTab>& output, std::string& error) {
    for (const auto& value : values) {
        const auto& object = get_or_empty<Object>(value);
        OpenViewTab tab;
        tab.name = string_field(object, "name");
        tab.filter_expression = string_field(object, "filter_expression");
        tab.selected_task_id = string_field(object, "selected_task_id");
        tab.scroll_value = int_field(object, "scroll_value");
        tab.all_tasks = bool_field(object, "all_tasks");
        tab.layout = json_view_layout(object);
        tab.hidden_columns = json_hidden_columns(object);
        tab.expanded_task_ids = json_expanded_task_ids(object);
        tab.expansion_initialized = bool_field(object, "expansion_initialized", false);
        if (!parse_task_sort(string_field(object, "sort", "manual"), tab.sort)) {
            error = "invalid open view tab sort";
            return false;
        }
        if (!tab.name.empty()) output.push_back(std::move(tab));
    }
    return true;
}

FormattingAppearance load_appearance(const Object& object) {
    FormattingAppearance appearance;
    if (object.contains("foreground")) appearance.foreground = string_field(object, "foreground");
    if (object.contains("background")) appearance.background = string_field(object, "background");
    if (object.contains("bold")) appearance.bold = bool_field(object, "bold");
    if (object.contains("italic")) appearance.italic = bool_field(object, "italic");
    if (object.contains("strikethrough")) appearance.strikethrough = bool_field(object, "strikethrough");
    return appearance;
}

bool load_formatting_rules(const Array& values, std::vector<FormattingRule>& output) {
    for (const auto& value : values) {
        const auto& object = get_or_empty<Object>(value);
        FormattingRule rule;
        rule.name = string_field(object, "name");
        rule.enabled = bool_field(object, "enabled", true);
        rule.project_id = string_field(object, "project_id");
        rule.tag = string_field(object, "tag");
        rule.title_contains = string_field(object, "title_contains");
        if (object.contains("overdue")) rule.overdue = bool_field(object, "overdue");
        rule.status = json_status(object, "status");
        rule.priority = json_priority(object, "priority");
        rule.appearance = load_appearance(get_or_empty<Object>(field(object, "appearance")));
        if (!rule.name.empty()) output.push_back(std::move(rule));
    }
    return true;
}

Object save_appearance(const FormattingAppearance& appearance) {
    Object object;
    if (appearance.foreground) object["foreground"] = *appearance.foreground;
    if (appearance.background) object["background"] = *appearance.background;
    if (appearance.bold) object["bold"] = *appearance.bold;
    if (appearance.italic) object["italic"] = *appearance.italic;
    if (appearance.strikethrough) object["strikethrough"] = *appearance.strikethrough;
    return object;
}

Array save_formatting_rules(const std::vector<FormattingRule>& rules) {
    Array values;
    for (const auto& rule : rules) {
        Object object;
        object["name"] = rule.name;
        object["enabled"] = rule.enabled;
        if (!rule.project_id.empty()) object["project_id"] = rule.project_id;
        if (!rule.tag.empty()) object["tag"] = rule.tag;
        if (rule.status) object["status"] = to_string(*rule.status);
        if (rule.priority) object["priority"] = to_string(*rule.priority);
        if (!rule.title_contains.empty()) object["title_contains"] = rule.title_contains;
        if (rule.overdue) object["overdue"] = *rule.overdue;
        object["appearance"] = save_appearance(rule.appearance);
        values.emplace_back(std::move(object));
    }
    return values;
}

Array save_view_tabs(const std::vector<OpenViewTab>& tabs) {
    Array values;
    for (const auto& tab : tabs) {
        Object object;
        object["name"] = tab.name;
        object["filter_expression"] = tab.filter_expression;
        object["sort"] = to_string(tab.sort);
        object["selected_task_id"] = tab.selected_task_id;
        object["scroll_value"] = tab.scroll_value;
        object["all_tasks"] = tab.all_tasks;
        object["layout"] = tab.layout == "table" ? "table" : "list";
        Array hidden_columns;
        for (const auto column : tab.hidden_columns) {
            if (column >= 1 && column <= 5) hidden_columns.emplace_back(column);
        }
        object["hidden_columns"] = hidden_columns;
        Array expanded_task_ids;
        for (const auto& id : tab.expanded_task_ids) {
            if (!id.empty()) expanded_task_ids.emplace_back(id);
        }
        object["expanded_task_ids"] = expanded_task_ids;
        object["expansion_initialized"] = tab.expansion_initialized;
        values.emplace_back(std::move(object));
    }
    return values;
}

Array save_keyboard_overrides(const std::vector<KeyBinding>& bindings) {
    Array values;
    for (const auto& binding : bindings) {
        Object object;
        object["command_id"] = binding.command_id;
        object["shortcut"] = binding.shortcut;
        object["context"] = binding.context;
        values.emplace_back(std::move(object));
    }
    return values;
}

void load_string_map(const Object& object, std::unordered_map<std::string, std::string>& output) {
    for (const auto& [key, value] : object) output[key] = get_or_empty<std::string>(value);
}

Object save_string_map(const std::unordered_map<std::string, std::string>& input) {
    Object object;
    for (const auto& [key, value] : input) object[key] = value;
    return object;
}

void load_theme_overrides(const Object& object, Settings& settings) {
    for (const auto& [theme, colors] : object)
        load_string_map(get_or_empty<Object>(colors), settings.theme_overrides[theme]);
}

Object save_theme_overrides(const Settings& settings) {
    Object object;
    for (const auto& [theme, colors] : settings.theme_overrides) {
        if (!colors.empty()) object[theme] = save_string_map(colors);
    }
    return object;
}

Array save_views(const std::vector<SavedView>& views) {
    Array values;
    for (const auto& view : views) {
        Object object;
        object["name"] = view.name;
        object["filter_expression"] = view.filter_expression;
        object["sort"] = to_string(view.sort);
        object["layout"] = view.layout == "table" ? "table" : "list";
        Array hidden_columns;
        for (const auto column : view.hidden_columns) {
            if (column >= 1 && column <= 5) hidden_columns.emplace_back(column);
        }
        object["hidden_columns"] = hidden_columns;
        Array expanded_task_ids;
        for (const auto& id : view.expanded_task_ids) {
            if (!id.empty()) expanded_task_ids.emplace_back(id);
        }
        object["expanded_task_ids"] = expanded_task_ids;
        object["expansion_initialized"] = view.expansion_initialized;
        values.emplace_back(std::move(object));
    }
    return values;
}

Object recognized_settings(const Settings& settings);

bool validate_settings_types(const Object& object, std::string& error) {
    const auto defaults = recognized_settings(Settings{});
    for (const auto& [key, expected] : defaults) {
        const auto it = object.find(key);
        if (it == object.end()) continue;
        const auto& value = it->second;
        const bool integer = expected.type() == JsonValue::Type::Int64;
        if (value.type() != expected.type() && !(integer && value.type() == JsonValue::Type::Double)) {
            error = "invalid settings type: " + key;
            return false;
        }
        if (integer && !exact_integer(value)) {
            error = "settings integer out of range: " + key;
            return false;
        }
    }
    return true;
}

}  // namespace

SettingsResult load_settings(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return Settings{};
    std::string bytes;
    auto result = read_object(path, bytes);
    if (std::holds_alternative<SettingsError>(result)) return std::get<SettingsError>(result);
    auto object = std::get<Object>(std::move(result));
    std::string type_error;
    if (!validate_settings_types(object, type_error)) return SettingsError{type_error};
    Settings settings;
    settings.schema_version = int_field(object, "schema_version", 1);
    if (settings.schema_version != 1) return SettingsError{"unsupported settings schema version"};
    settings.workspace_name = string_field(object, "workspace_name");
    settings.timezone = string_field(object, "timezone", "UTC");
    settings.theme = string_field(object, "theme", "system");
    load_theme_overrides(get_or_empty<Object>(field(object, "theme_overrides")), settings);
    settings.density = string_field(object, "density", "comfortable");
    settings.keyboard_preset = string_field(object, "keyboard_preset", "browser");
    settings.window_width = std::max(900, int_field(object, "window_width", 1280));
    settings.window_height = std::max(600, int_field(object, "window_height", 820));
    settings.task_pane_width = std::max(300, int_field(object, "task_pane_width", 500));
    settings.details_visible = bool_field(object, "details_visible", true);
    settings.details_pane_width = std::max(360, int_field(object, "details_pane_width", 600));
    settings.toolbar_visible = bool_field(object, "toolbar_visible", true);
    settings.active_view_tab = std::max(0, int_field(object, "active_view_tab", 0));
    for (const auto& value : get_or_empty<Array>(field(object, "delivered_reminder_keys"))) {
        const auto key = get_or_empty<std::string>(value);
        if (!key.empty()) settings.delivered_reminder_keys.push_back(key);
    }
    for (const auto& value : get_or_empty<Array>(field(object, "dismissed_reminder_keys"))) {
        if (!get_or_empty<std::string>(value).empty()) settings.dismissed_reminder_keys.push_back(get_or_empty<std::string>(value));
    }
    load_string_map(get_or_empty<Object>(field(object, "snoozed_reminder_until")), settings.snoozed_reminder_until);
    load_string_map(get_or_empty<Object>(field(object, "tag_colors")), settings.tag_colors);
    load_string_map(get_or_empty<Object>(field(object, "project_icons")), settings.project_icons);
    for (const auto& value : get_or_empty<Array>(field(object, "keyboard_overrides"))) {
        const auto& override_value = get_or_empty<Object>(value);
        const auto command_id = string_field(override_value, "command_id");
        if (!command_id.empty()) settings.keyboard_overrides.push_back({command_id,
            string_field(override_value, "shortcut"),
            string_field(override_value, "context", "global")});
    }
    std::string error;
    if (!load_saved_views(get_or_empty<Array>(field(object, "saved_views")), settings.saved_views, error)) return SettingsError{error};
    if (!load_open_view_tabs(get_or_empty<Array>(field(object, "open_view_tabs")), settings.open_view_tabs, error)) return SettingsError{error};
    if (!load_formatting_rules(get_or_empty<Array>(field(object, "formatting_rules")), settings.formatting_rules)) return SettingsError{"invalid formatting rules"};
    settings.original_json = std::move(object);
    settings.recognized_json = recognized_settings(settings);
    settings.source_hash = WorkspaceStore::hash_bytes(bytes);
    return settings;
}

namespace {
Object recognized_settings(const Settings& settings) {
    Object object;
    object["schema_version"] = settings.schema_version;
    object["workspace_name"] = settings.workspace_name;
    object["timezone"] = settings.timezone;
    object["theme"] = settings.theme;
    object["theme_overrides"] = save_theme_overrides(settings);
    object["density"] = settings.density;
    object["keyboard_preset"] = settings.keyboard_preset;
    object["window_width"] = settings.window_width;
    object["window_height"] = settings.window_height;
    object["task_pane_width"] = settings.task_pane_width;
    object["details_visible"] = settings.details_visible;
    object["details_pane_width"] = std::max(360, settings.details_pane_width);
    object["toolbar_visible"] = settings.toolbar_visible;
    object["active_view_tab"] = settings.active_view_tab;
    Array delivered_keys;
    for (const auto& key : settings.delivered_reminder_keys) delivered_keys.emplace_back(key);
    object["delivered_reminder_keys"] = delivered_keys;
    Array dismissed_keys;
    for (const auto& key : settings.dismissed_reminder_keys) dismissed_keys.emplace_back(key);
    object["dismissed_reminder_keys"] = dismissed_keys;
    object["snoozed_reminder_until"] = save_string_map(settings.snoozed_reminder_until);
    object["tag_colors"] = save_string_map(settings.tag_colors);
    object["project_icons"] = save_string_map(settings.project_icons);
    object["keyboard_overrides"] = save_keyboard_overrides(settings.keyboard_overrides);
    object["saved_views"] = save_views(settings.saved_views);
    object["open_view_tabs"] = save_view_tabs(settings.open_view_tabs);
    object["formatting_rules"] = save_formatting_rules(settings.formatting_rules);
    return object;
}

// Apply only known-field changes to the original tree. Arrays use stable object
// keys so extensions follow a view/rule/binding when it moves in the UI.
std::string item_key(const JsonValue& value) {
    const auto& object = get_or_empty<Object>(value);
    for (const auto* key : {"id", "command_id", "name"}) {
        if (object.contains(key)) return string_field(object, key);
    }
    return {};
}

JsonValue preserve_extensions(const JsonValue& original, const JsonValue& before, const JsonValue& after);

size_t matching_item(const Array& values, const std::string& key) {
    if (key.empty()) return values.size();
    for (size_t i = 0; i < values.size(); ++i) {
        if (item_key(values[i]) == key) return i;
    }
    return values.size();
}

Array preserve_array(const Array& original, const Array& before, const Array& after) {
    Array result;
    for (size_t i = 0; i < after.size(); ++i) {
        auto match = matching_item(before, item_key(after[i]));
        // A rename retains extensions by position only if the old identity disappeared.
        if (match == before.size() && i < before.size() &&
            matching_item(after, item_key(before[i])) == after.size()) match = i;
        const auto index = match == before.size() ? original.size() : matching_item(original, item_key(before[match]));
        if (index < original.size())
            result.push_back(preserve_extensions(original[index], before[match], after[i]));
        else result.push_back(after[i]);
    }
    return result;
}

Object merge_fields(const Object& original, const Object& before, const Object& after) {
    auto result = original;
    for (const auto& [key, value] : before) {
        if (!after.contains(key)) result.erase(key);
    }
    for (const auto& [key, value] : after) {
        const auto& old = field(before, key);
        // An unchanged default may have been absent on disk. Keep it absent.
        if (old != value) result[key] = preserve_extensions(field(original, key), old, value);
    }
    return result;
}

JsonValue preserve_extensions(const JsonValue& original, const JsonValue& before, const JsonValue& after) {
    if (before == after) return original;
    if (const auto* next = after.getIf<Object>())
        return merge_fields(get_or_empty<Object>(original), get_or_empty<Object>(before), *next);
    if (const auto* next = after.getIf<Array>())
        return preserve_array(get_or_empty<Array>(original), get_or_empty<Array>(before), *next);
    return after;
}

}  // namespace

bool settings_changed(const Settings& settings) {
    return recognized_settings(settings) != settings.recognized_json;
}

bool save_settings(const std::filesystem::path& path, const Settings& settings, std::string& error) {
    if (settings.schema_version != 1) { error = "unsupported settings schema version"; return false; }
    const auto recognized = recognized_settings(settings);
    auto object = merge_fields(settings.original_json, settings.recognized_json, recognized);
    std::ifstream input(path, std::ios::binary);
    const std::string current((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    input.close();
    std::string bytes;
    try {
        bytes = JsonValue(object).serialize(4) + '\n';
    } catch (const std::invalid_argument& failure) {
        error = failure.what();
        return false;
    }
    if (!settings.source_hash.empty() && WorkspaceStore::hash_bytes(current) != settings.source_hash) {
        retain_conflict(path.parent_path(), "settings", current, bytes, error);
        return false;
    }
    if (settings.source_hash.empty() && std::filesystem::exists(path)) {
        error = "existing settings must be loaded successfully before saving";
        return false;
    }
    if (recognized == settings.recognized_json && !settings.source_hash.empty()) return true;
    if (!nuski::core::AtomicFile::write(path, bytes, &error, true)) return false;
    settings.source_hash = WorkspaceStore::hash_bytes(bytes);
    settings.original_json = std::move(object);
    settings.recognized_json = recognized;
    return true;
}

}  // namespace todobench
