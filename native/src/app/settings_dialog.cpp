// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/settings_dialog.h"

#include "app/color_picker.h"
#include "app/theme.h"
#include "app/theme_editor.h"

#include "domain/timezone.h"
#include "storage/login_item.h"
#include "storage/machine_state.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <nuski/ui/controls.h>
#include <nuski/ui/data_views.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/text_controls.h>
#include <nuski/window/window.h>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace todobench {
namespace {

namespace ui = nuski::ui;

constexpr std::array<std::string_view, 6> kTabKeys{
    "general", "appearance", "rules", "tags", "projects", "keyboard"};
constexpr std::array<std::string_view, 6> kTabLabels{
    "General", "Appearance", "Formatting Rules", "Tags", "Projects", "Keyboard"};

struct ScopedFlag {
    bool& flag;
    explicit ScopedFlag(bool& target) noexcept : flag(target) { flag = true; }
    ~ScopedFlag() { flag = false; }
    ScopedFlag(const ScopedFlag&) = delete;
    ScopedFlag& operator=(const ScopedFlag&) = delete;
};

constexpr bool ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view trim_ascii(std::string_view text) noexcept {
    std::size_t first = 0;
    std::size_t last = text.size();
    while (first < last && ascii_space(text[first])) ++first;
    while (last > first && ascii_space(text[last - 1])) --last;
    return text.substr(first, last - first);
}

std::string trim_copy(std::string_view text) {
    return std::string(trim_ascii(text));
}

std::size_t index_of(const std::vector<std::string>& values, const std::string& sought) {
    const auto found = std::find(values.begin(), values.end(), sought);
    return found == values.end() ? 0 : static_cast<std::size_t>(found - values.begin());
}

std::size_t tab_index(std::string_view key) {
    for (std::size_t index = 0; index < kTabKeys.size(); ++index) {
        if (kTabKeys[index] == key) return index;
    }
    return 0;
}

std::size_t optional_bool_index(std::optional<bool> value) {
    return !value ? 0 : (*value ? 1 : 2);
}

std::optional<bool> optional_bool_value(const ui::ComboBox& box) {
    if (box.currentIndex() == 1) return true;
    if (box.currentIndex() == 2) return false;
    return std::nullopt;
}

void select_optional_bool(ui::ComboBox& box, std::optional<bool> value) {
    box.select(optional_bool_index(value));
}

std::optional<TaskStatus> selected_status(const ui::ComboBox& box) {
    if (box.currentIndex() == 0) return std::nullopt;
    TaskStatus value{};
    return parse_task_status(box.value, value) ? std::optional<TaskStatus>(value) : std::nullopt;
}

std::optional<Priority> selected_priority(const ui::ComboBox& box) {
    if (box.currentIndex() == 0) return std::nullopt;
    Priority value{};
    return parse_priority(box.value, value) ? std::optional<Priority>(value) : std::nullopt;
}

std::vector<KeyBinding> preset_bindings(const std::string& preset) {
    return preset == "total_commander" ? total_commander_bindings() : browser_bindings();
}

std::vector<KeyBinding> effective_bindings(const Settings& settings) {
    auto bindings = preset_bindings(settings.keyboard_preset);
    for (const auto& override_value : settings.keyboard_overrides) {
        const auto found = std::find_if(bindings.begin(), bindings.end(), [&](const KeyBinding& binding) {
            return binding.command_id == override_value.command_id;
        });
        if (found == bindings.end()) bindings.push_back(override_value);
        else *found = override_value;
    }
    return bindings;
}

std::vector<KeyBinding> changed_overrides(const std::vector<KeyBinding>& base,
                                          const std::vector<KeyBinding>& edited) {
    std::vector<KeyBinding> overrides;
    for (const auto& binding : edited) {
        const auto found = std::find_if(base.begin(), base.end(), [&](const KeyBinding& candidate) {
            return candidate.command_id == binding.command_id;
        });
        if (found == base.end() || found->shortcut != binding.shortcut || found->context != binding.context) {
            overrides.push_back(binding);
        }
    }
    return overrides;
}

struct ProjectOption {
    std::string id;
    std::string label;
};

std::vector<ProjectOption> project_options(
    const std::unordered_map<std::string, std::string>& project_names,
    const std::vector<FormattingRule>& rules) {
    std::vector<ProjectOption> options;
    for (const auto& [id, name] : project_names) options.push_back({id, name});
    for (const auto& rule : rules) {
        const bool known = project_names.contains(rule.project_id) || rule.project_id.empty();
        const bool present = std::any_of(options.begin(), options.end(), [&](const ProjectOption& option) {
            return option.id == rule.project_id;
        });
        if (!known && !present) options.push_back({rule.project_id, "Unknown (" + rule.project_id + ")"});
    }
    std::sort(options.begin(), options.end(), [](const ProjectOption& left, const ProjectOption& right) {
        return left.label < right.label;
    });
    options.insert(options.begin(), {{}, "Any project"});
    return options;
}

std::vector<std::string> project_option_labels(const std::vector<ProjectOption>& options) {
    std::vector<std::string> labels;
    labels.reserve(options.size());
    for (const auto& option : options) labels.push_back(option.label);
    return labels;
}

bool valid_rule(const FormattingRule& rule) {
    if (trim_ascii(rule.name).empty()) return false;
    if (rule.appearance.foreground && !valid_theme_color(*rule.appearance.foreground)) return false;
    return !rule.appearance.background || valid_theme_color(*rule.appearance.background);
}

template <class W, class... Args>
W& add_form_row(ui::FlexBox& form, std::string label_text, std::string semantic_id, Args&&... args) {
    auto& row = form.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
    row.align = ui::Align::Center;
    auto& label = row.emplace<ui::Label>(std::move(label_text), 13.f);
    label.preferred.width = 148.f;
    label.minSize.width = 116.f;
    label.flexShrink = 0.f;
    auto& control = row.emplace<W>(std::forward<Args>(args)...);
    control.semanticId = std::move(semantic_id);
    control.flexGrow = 1.f;
    return control;
}

ui::Button& add_button(ui::FlexBox& parent, std::string caption, std::string semantic_id,
                       ui::ButtonVariant variant = ui::ButtonVariant::Tonal) {
    auto& button = parent.emplace<ui::Button>(std::move(caption), variant);
    button.semanticId = std::move(semantic_id);
    button.flexShrink = 0.f;
    return button;
}

class ColorSwatchButton final : public ui::Button {
public:
    explicit ColorSwatchButton(std::string title)
        : ui::Button({}, ui::ButtonVariant::Tonal) {
        accessibleName = std::move(title);
        tooltip = accessibleName;
        preferred = {34.f, 34.f};
        minSize = {34.f, 34.f};
        flexShrink = 0.f;
    }

    void set_color(std::optional<nuski::Color> color) {
        color_ = color;
        if (color) value = format_hex_color(*color);
    }

    void paint(nuski::gfx::Painter& painter, ui::UiContext& ctx) override {
        const auto box = states.pressed ? ui::inset(bounds, 1.f, 1.f) : bounds;
        ctx.fill(painter, box, color_.value_or(ctx.theme.surface), 5.f);
        ctx.outline(painter, box, hovered ? ctx.theme.borderStrong : ctx.theme.border, 5.f,
                    hovered ? 1.5f : 1.f);
        if (!color_) {
            ctx.text(painter, box, "?", ctx.theme.textSecondary, 13.f, true, false);
        }
    }

private:
    std::optional<nuski::Color> color_;
};

std::vector<std::vector<std::string>> tag_table_rows(
    const std::vector<std::pair<std::string, std::string>>& rows) {
    std::vector<std::vector<std::string>> result;
    result.reserve(rows.size());
    for (const auto& [tag, color] : rows) result.push_back({tag, color});
    return result;
}

std::string unique_tag_name(const std::vector<std::pair<std::string, std::string>>& rows) {
    for (int suffix = 0;; ++suffix) {
        const std::string candidate = suffix == 0 ? "tag" : "tag-" + std::to_string(suffix + 1);
        const auto exists = std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
            return row.first == candidate;
        });
        if (!exists) return candidate;
    }
}

}  // namespace

class SettingsDialog::Impl {
public:
    Impl(SettingsDialog& owner,
         const Settings& initial,
         std::unordered_map<std::string, std::string> names,
         bool tray_available,
         ui::OverlayStack* overlays,
         nuski::ThreadPool* dialog_pool)
        : owner(owner),
          working(initial),
          project_names(std::move(names)),
          tray_available(tray_available),
          overlays(overlays),
          dialog_pool(dialog_pool) {
        keyboard_checkpoint = working.keyboard_overrides;
        projects = project_options(project_names, working.formatting_rules);
        for (const auto& [tag, color] : working.tag_colors) tag_rows.emplace_back(tag, color);
        std::sort(tag_rows.begin(), tag_rows.end(), [](const auto& left, const auto& right) {
            return left.first < right.first;
        });
    }

    void build(bool open_appearance) {
        owner.preferred = {820.f, 640.f};
        owner.minSize = {680.f, 500.f};
        build_shell();
        build_general_page(add_page());
        theme_editor = &owner_pages->emplace<ThemeEditor>(working, overlays);
        theme_editor->semanticId = "settingsDialog/appearanceEditor";
        build_rules_page(add_page());
        build_tags_page(add_page());
        build_projects_page(add_page());
        build_keyboard_page(add_page());
        build_dialog_buttons();
        (void)tabs->selectKey(open_appearance ? "appearance" : "general");
        owner_pages->active = tab_index(open_appearance ? "appearance" : "general");
    }

    struct ProjectRow {
        std::string id;
        ui::LineEdit* path{};
    };

    struct KeyboardRow {
        ui::Label* command{};
        ui::LineEdit* shortcut{};
        ui::Label* context{};
        ui::FlexBox* row{};
    };

    SettingsDialog& owner;
    Settings working;
    std::unordered_map<std::string, std::string> project_names;
    bool tray_available{};
    ui::OverlayStack* overlays{};
    nuski::ThreadPool* dialog_pool{};
    bool syncing{};

    ui::TabBar* tabs{};
    ui::StackBox* owner_pages{};
    ui::Label* error_banner{};
    ThemeEditor* theme_editor{};

    ui::LineEdit* workspace_name{};
    ui::LineEdit* timezone_edit{};
    ui::ComboBox* timezone_suggestions{};
    ui::ComboBox* density{};
    ui::ComboBox* keyboard_preset{};
    ui::CheckBox* start_at_login{};
    ui::CheckBox* hide_to_tray{};
    ui::SpinBox* task_pane_width{};
    ui::CheckBox* toolbar_visible{};
    std::vector<std::string> timezone_options;

    std::vector<ProjectOption> projects;
    ui::TableView* rule_list{};
    std::size_t editing_rule{std::string::npos};
    ui::LineEdit* rule_name{};
    ui::CheckBox* rule_enabled{};
    ui::ComboBox* rule_project{};
    ui::LineEdit* rule_tag{};
    ui::ComboBox* rule_status{};
    ui::ComboBox* rule_priority{};
    ui::LineEdit* rule_title{};
    ui::ComboBox* rule_overdue{};
    ui::LineEdit* rule_foreground{};
    ui::LineEdit* rule_background{};
    ColorSwatchButton* rule_foreground_swatch{};
    ColorSwatchButton* rule_background_swatch{};
    ui::ComboBox* rule_bold{};
    ui::ComboBox* rule_italic{};
    ui::ComboBox* rule_strike{};

    ui::TableView* tag_table{};
    ui::LineEdit* tag_name{};
    ui::LineEdit* tag_color{};
    ui::Button* tag_choose{};
    ui::Button* tag_remove{};
    std::vector<std::pair<std::string, std::string>> tag_rows;

    std::vector<ProjectRow> project_rows;
    std::vector<KeyboardRow> keyboard_rows;
    std::vector<KeyBinding> keyboard_checkpoint;
    nuski::Future<bool> pending_file_dialog;

    ui::FlexBox& add_page() {
        auto& page = owner_pages->emplace<ui::FlexBox>(ui::Direction::Column, 10.f, 8.f);
        page.flexGrow = 1.f;
        return page;
    }

    void build_shell() {
        tabs = &owner.body.emplace<ui::TabBar>();
        tabs->semanticId = "settingsDialog/tabs";
        for (std::size_t index = 0; index < kTabKeys.size(); ++index) {
            tabs->addTab(std::string(kTabKeys[index]), std::string(kTabLabels[index]));
        }
        owner.keep(tabs->changed.connect([this](const std::string& key) { select_tab(key); }));

        error_banner = &owner.body.emplace<ui::Label>("", 13.f, true);
        error_banner->semanticId = "settingsDialog/error";
        error_banner->role = ui::SemanticRole::Alert;
        error_banner->wordWrap = true;
        error_banner->visible = false;

        owner_pages = &owner.body.emplace<ui::StackBox>();
        owner_pages->semanticId = "settingsDialog/pages";
        owner_pages->flexGrow = 1.f;
        owner_pages->minSize = {620.f, 420.f};
    }

    void build_dialog_buttons() {
        auto& cancel = add_button(owner.buttonBar, "Cancel", "settingsDialog/cancel", ui::ButtonVariant::Ghost);
        auto& ok = add_button(owner.buttonBar, "OK", "settingsDialog/ok", ui::ButtonVariant::Primary);
        owner.keep(cancel.clicked.connect(nuski::WeakRef<SettingsDialog>(owner), &SettingsDialog::reject));
        owner.keep(ok.clicked.connect(nuski::WeakRef<SettingsDialog>(owner), [](SettingsDialog& dialog) {
            (void)dialog.try_apply();
        }));
    }

    void build_general_page(ui::FlexBox& page) {
        auto& scroll = page.emplace<ui::ScrollArea>();
        scroll.flexGrow = 1.f;
        auto& form = scroll.emplace<ui::FlexBox>(ui::Direction::Column, 7.f, 4.f);
        workspace_name = &add_form_row<ui::LineEdit>(form, "Workspace name", "settingsDialog/workspaceName", working.workspace_name);
        build_timezone_row(form);
        density = &add_form_row<ui::ComboBox>(form, "Density", "settingsDialog/density",
                                              std::vector<std::string>{"comfortable", "compact"},
                                              working.density == "compact" ? 1 : 0);
        keyboard_preset = &add_form_row<ui::ComboBox>(
            form, "Keyboard preset", "settingsDialog/keyboardPreset",
            std::vector<std::string>{"browser", "total_commander"},
            working.keyboard_preset == "total_commander" ? 1 : 0);
        owner.keep(keyboard_preset->changed.connect([this](std::size_t index) { keyboard_preset_changed(index); }));

        start_at_login = &add_form_row<ui::CheckBox>(form, "Startup", "settingsDialog/startAtLogin",
                                                     "Start at login on this computer", login_item_enabled());
        hide_to_tray = &add_form_row<ui::CheckBox>(form, "Close behavior", "settingsDialog/hideToTray",
                                                   "Keep running in the tray when the window is closed",
                                                   hide_to_tray_enabled());
        hide_to_tray->states.enabled = tray_available;
        task_pane_width = &add_form_row<ui::SpinBox>(form, "Task pane width", "settingsDialog/taskPaneWidth",
                                                     300.0, 1200.0, static_cast<double>(working.task_pane_width), 1.0, 0);
        toolbar_visible = &add_form_row<ui::CheckBox>(form, "Toolbar", "settingsDialog/toolbarVisible",
                                                      "Show the main action toolbar", working.toolbar_visible);
        wire_general_inputs();
    }

    void wire_general_inputs() {
        owner.keep(workspace_name->changed.connect([this](const std::string& text) {
            if (!syncing) working.workspace_name = text;
        }));
        owner.keep(timezone_edit->changed.connect([this](const std::string& text) {
            if (!syncing) working.timezone = trim_copy(text);
        }));
        owner.keep(density->changed.connect([this](std::size_t index) {
            if (!syncing) working.density = index == 1 ? "compact" : "comfortable";
        }));
        owner.keep(task_pane_width->valueChanged.connect([this](double value) {
            if (!syncing) working.task_pane_width = static_cast<int>(value);
        }));
        owner.keep(toolbar_visible->toggled.connect([this](bool checked) {
            if (!syncing) working.toolbar_visible = checked;
        }));
    }

    void build_timezone_row(ui::FlexBox& form) {
        auto& row = form.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        row.align = ui::Align::Center;
        auto& label = row.emplace<ui::Label>("Timezone", 13.f);
        label.preferred.width = 148.f;
        label.minSize.width = 116.f;
        label.flexShrink = 0.f;

        timezone_edit = &row.emplace<ui::LineEdit>(working.timezone);
        timezone_edit->semanticId = "settingsDialog/timezone";
        timezone_edit->accessibleName = "IANA timezone";
        timezone_edit->placeholder = "America/Los_Angeles";
        timezone_edit->flexGrow = 1.f;

        timezone_options = available_iana_timezone_ids();
        if (timezone_options.empty()) timezone_options.push_back("UTC");
        timezone_suggestions = &row.emplace<ui::ComboBox>(timezone_options, index_of(timezone_options, working.timezone));
        timezone_suggestions->semanticId = "settingsDialog/timezoneSuggestions";
        timezone_suggestions->accessibleName = "Timezone suggestions";
        timezone_suggestions->preferred.width = 210.f;
        timezone_suggestions->flexShrink = 0.f;
        owner.keep(timezone_suggestions->changed.connect([this](std::size_t index) {
            if (!syncing && index < timezone_options.size()) {
                syncing = true;
                timezone_edit->setText(timezone_options[index]);
                syncing = false;
            }
        }));
        owner.keep(timezone_edit->changed.connect([this](const std::string& value) {
            if (syncing) return;
            const auto matched = std::find(timezone_options.begin(), timezone_options.end(), trim_ascii(value));
            if (matched != timezone_options.end()) {
                syncing = true;
                timezone_suggestions->select(static_cast<std::size_t>(matched - timezone_options.begin()));
                syncing = false;
            }
        }));
    }

    void build_rules_page(ui::FlexBox& page) {
        auto& columns = page.emplace<ui::FlexBox>(ui::Direction::Row, 10.f);
        columns.flexGrow = 1.f;
        rule_list = &columns.emplace<ui::TableView>();
        rule_list->semanticId = "settingsDialog/ruleList";
        rule_list->preferred = {190.f, 320.f};
        rule_list->minSize = {150.f, 240.f};
        rule_list->flexGrow = 1.f;
        rule_list->setColumns({{"rule", "Rule", 170.f, 90.f, false, false}});
        owner.keep(rule_list->selectionChanged.connect([this](std::size_t row) { rule_selection_changed(row); }));

        auto& scroll = columns.emplace<ui::ScrollArea>();
        scroll.flexGrow = 3.f;
        auto& form = scroll.emplace<ui::FlexBox>(ui::Direction::Column, 6.f, 4.f);
        build_rule_form(form);
        build_rule_buttons(form);
        refresh_rule_list();
        if (!working.formatting_rules.empty()) select_rule(0);
    }

    void build_rule_form(ui::FlexBox& form) {
        rule_name = &add_form_row<ui::LineEdit>(form, "Name", "settingsDialog/ruleName");
        rule_status = &add_form_row<ui::ComboBox>(form, "Status", "settingsDialog/ruleStatus",
                                                  std::vector<std::string>{"Any", "todo", "in_progress", "waiting", "done", "cancelled"});
        rule_priority = &add_form_row<ui::ComboBox>(form, "Priority", "settingsDialog/rulePriority",
                                                    std::vector<std::string>{"Any", "none", "low", "normal", "high", "urgent"});
        rule_project = &add_form_row<ui::ComboBox>(form, "Project", "settingsDialog/ruleProject", project_option_labels(projects));
        rule_tag = &add_form_row<ui::LineEdit>(form, "Tag", "settingsDialog/ruleTag");
        rule_title = &add_form_row<ui::LineEdit>(form, "Title contains", "settingsDialog/ruleTitleContains");
        rule_overdue = &add_form_row<ui::ComboBox>(form, "Overdue", "settingsDialog/ruleOverdue",
                                                   std::vector<std::string>{"Unset", "On", "Off"});
        add_rule_color_row(form, "Foreground", "settingsDialog/ruleForeground", rule_foreground, rule_foreground_swatch);
        add_rule_color_row(form, "Background", "settingsDialog/ruleBackground", rule_background, rule_background_swatch);
        rule_bold = &add_form_row<ui::ComboBox>(form, "Bold", "settingsDialog/ruleBold",
                                                std::vector<std::string>{"Unset", "On", "Off"});
        rule_italic = &add_form_row<ui::ComboBox>(form, "Italic", "settingsDialog/ruleItalic",
                                                  std::vector<std::string>{"Unset", "On", "Off"});
        rule_strike = &add_form_row<ui::ComboBox>(form, "Strikethrough", "settingsDialog/ruleStrikethrough",
                                                  std::vector<std::string>{"Unset", "On", "Off"});
        rule_enabled = &add_form_row<ui::CheckBox>(form, "Enabled", "settingsDialog/ruleEnabled", "Enabled", true);
        wire_rule_inputs();
    }

    void rule_input_changed() {
        if (!syncing) sync_rule_form();
    }

    void wire_rule_inputs() {
        owner.keep(rule_name->changed.connect([this](const std::string&) { rule_input_changed(); }));
        owner.keep(rule_enabled->toggled.connect([this](bool) { rule_input_changed(); }));
        owner.keep(rule_project->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_tag->changed.connect([this](const std::string&) { rule_input_changed(); }));
        owner.keep(rule_status->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_priority->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_title->changed.connect([this](const std::string&) { rule_input_changed(); }));
        owner.keep(rule_overdue->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_foreground->changed.connect([this](const std::string&) { rule_input_changed(); }));
        owner.keep(rule_background->changed.connect([this](const std::string&) { rule_input_changed(); }));
        owner.keep(rule_bold->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_italic->changed.connect([this](std::size_t) { rule_input_changed(); }));
        owner.keep(rule_strike->changed.connect([this](std::size_t) { rule_input_changed(); }));
    }

    void add_rule_color_row(ui::FlexBox& form, const std::string& label_text, const std::string& semantic_id,
                            ui::LineEdit*& field, ColorSwatchButton*& swatch) {
        field = &add_form_row<ui::LineEdit>(form, label_text, semantic_id);
        field->monospace = true;
        field->placeholder = "#RRGGBB";
        auto* row = field->parent();
        swatch = &row->emplace<ColorSwatchButton>("Choose " + label_text);
        swatch->semanticId = semantic_id + "Swatch";
        owner.keep(field->changed.connect(
            [swatch](const std::string& text) { swatch->set_color(parse_hex_color(trim_ascii(text))); }));
        owner.keep(swatch->clicked.connect([this, field, label_text] {
            owner.open_color_picker_for(*field, label_text);
        }));
    }

    void build_rule_buttons(ui::FlexBox& form) {
        auto& buttons = form.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        auto& add = add_button(buttons, "Add", "settingsDialog/ruleAdd");
        auto& remove = add_button(buttons, "Remove", "settingsDialog/ruleRemove");
        auto& up = add_button(buttons, "Up", "settingsDialog/ruleUp");
        auto& down = add_button(buttons, "Down", "settingsDialog/ruleDown");
        owner.keep(add.clicked.connect([this] { add_rule(); }));
        owner.keep(remove.clicked.connect([this] { remove_rule(); }));
        owner.keep(up.clicked.connect([this] { move_rule(-1); }));
        owner.keep(down.clicked.connect([this] { move_rule(1); }));
    }

    void build_tags_page(ui::FlexBox& page) {
        tag_table = &page.emplace<ui::TableView>();
        tag_table->semanticId = "settingsDialog/tagTable";
        tag_table->flexGrow = 1.f;
        tag_table->minSize = {420.f, 180.f};
        tag_table->setColumns({{"tag", "Tag", 240.f, 100.f, false, true},
                               {"color", "Color", 130.f, 80.f, false, true}});
        owner.keep(tag_table->selectionChanged.connect([this](std::size_t row) { tag_selection_changed(row); }));

        auto& editor = page.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        editor.align = ui::Align::Center;
        auto& name_label = editor.emplace<ui::Label>("Tag", 13.f);
        name_label.flexShrink = 0.f;
        tag_name = &editor.emplace<ui::LineEdit>();
        tag_name->semanticId = "settingsDialog/tagName";
        tag_name->flexGrow = 1.f;
        auto& color_label = editor.emplace<ui::Label>("Color", 13.f);
        color_label.flexShrink = 0.f;
        tag_color = &editor.emplace<ui::LineEdit>();
        tag_color->semanticId = "settingsDialog/tagColor";
        tag_color->monospace = true;
        tag_color->placeholder = "#RRGGBB";
        tag_color->preferred.width = 110.f;
        tag_choose = &add_button(editor, "Choose color...", "settingsDialog/tagChooseColor");
        owner.keep(tag_name->changed.connect([this](const std::string& text) { tag_text_changed(0, text); }));
        owner.keep(tag_color->changed.connect([this](const std::string& text) { tag_text_changed(1, text); }));
        owner.keep(tag_choose->clicked.connect([this] { owner.open_color_picker_for(*tag_color, "Tag color"); }));

        auto& buttons = page.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        auto& add = add_button(buttons, "Add tag", "settingsDialog/tagAdd");
        tag_remove = &add_button(buttons, "Remove tag", "settingsDialog/tagRemove");
        owner.keep(add.clicked.connect([this] { add_tag(); }));
        owner.keep(tag_remove->clicked.connect([this] { remove_tag(); }));
        refresh_tag_table();
        if (!tag_rows.empty()) tag_table->selectRow(0);
        update_tag_editor_state();
    }

    void build_projects_page(ui::FlexBox& page) {
        auto& hint = page.emplace<ui::Label>(
            "Choose an image file for a project, clear an icon, or type a path directly.", 13.f, true);
        hint.wordWrap = true;
        auto& scroll = page.emplace<ui::ScrollArea>();
        scroll.flexGrow = 1.f;
        auto& rows = scroll.emplace<ui::FlexBox>(ui::Direction::Column, 6.f, 4.f);
        for (const auto& [id, path] : sorted_project_icons()) add_project_row(rows, id, path);
    }

    std::vector<std::pair<std::string, std::string>> sorted_project_icons() const {
        std::vector<std::pair<std::string, std::string>> values(working.project_icons.begin(), working.project_icons.end());
        for (const auto& entry : project_names) {
            const auto& id = entry.first;
            const auto present = std::any_of(values.begin(), values.end(), [&](const auto& value) {
                return value.first == id;
            });
            if (!present) values.emplace_back(id, "");
        }
        std::sort(values.begin(), values.end(), [&](const auto& left, const auto& right) {
            return project_display_name(left.first) < project_display_name(right.first);
        });
        return values;
    }

    std::string project_display_name(const std::string& id) const {
        const auto found = project_names.find(id);
        return found == project_names.end() ? id : found->second;
    }

    void add_project_row(ui::FlexBox& rows, const std::string& id, const std::string& path) {
        auto& row = rows.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        row.align = ui::Align::Center;
        auto& name = row.emplace<ui::Label>(project_display_name(id), 13.f);
        name.preferred.width = 170.f;
        name.minSize.width = 120.f;
        name.flexShrink = 0.f;
        auto& field = row.emplace<ui::LineEdit>(path);
        field.semanticId = "settingsDialog/projectIcon/" + id;
        field.accessibleName = project_display_name(id) + " icon path";
        field.flexGrow = 1.f;
        auto& choose = add_button(row, "Choose icon...", "settingsDialog/projectChoose/" + id);
        auto& clear = add_button(row, "Clear icon", "settingsDialog/projectClear/" + id);
        choose.states.enabled = dialog_pool != nullptr;
        choose.tooltip = dialog_pool ? "Choose an icon file" : "Type a path directly";
        project_rows.push_back({id, &field});
        owner.keep(field.changed.connect([this](const std::string&) {
            if (!syncing) commit_projects();
        }));
        owner.keep(choose.clicked.connect([this, &field] { owner.choose_project_icon(field); }));
        owner.keep(clear.clicked.connect([&field] { field.setText({}); }));
    }

    void build_keyboard_page(ui::FlexBox& page) {
        auto& hint = page.emplace<ui::Label>(
            "Edit shortcuts. Conflicting shortcuts must be resolved before settings can be applied.", 13.f, true);
        hint.wordWrap = true;
        auto& scroll = page.emplace<ui::ScrollArea>();
        scroll.flexGrow = 1.f;
        auto& rows = scroll.emplace<ui::FlexBox>(ui::Direction::Column, 4.f, 4.f);
        add_keyboard_header(rows);
        const std::size_t capacity = keyboard_capacity();
        keyboard_rows.reserve(capacity);
        for (std::size_t index = 0; index < capacity; ++index) add_keyboard_row(rows, index);
        refresh_keyboard_rows();
    }

    void add_keyboard_header(ui::FlexBox& rows) {
        auto& header = rows.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        auto& command = header.emplace<ui::Label>("Command", 13.f, true);
        command.preferred.width = 210.f;
        command.flexShrink = 0.f;
        auto& shortcut = header.emplace<ui::Label>("Shortcut", 13.f, true);
        shortcut.preferred.width = 180.f;
        shortcut.flexShrink = 0.f;
        auto& context = header.emplace<ui::Label>("Context", 13.f, true);
        context.flexGrow = 1.f;
    }

    std::size_t keyboard_capacity() const {
        const auto browser = browser_bindings().size() + working.keyboard_overrides.size();
        const auto commander = total_commander_bindings().size() + working.keyboard_overrides.size();
        return std::max({effective_bindings(working).size(), browser, commander, std::size_t{1}});
    }

    void add_keyboard_row(ui::FlexBox& rows, std::size_t index) {
        auto& row = rows.emplace<ui::FlexBox>(ui::Direction::Row, 8.f);
        row.align = ui::Align::Center;
        row.visible = false;
        auto& command = row.emplace<ui::Label>("", 13.f);
        command.preferred.width = 210.f;
        command.flexShrink = 0.f;
        auto& shortcut = row.emplace<ui::LineEdit>();
        shortcut.preferred.width = 180.f;
        shortcut.flexShrink = 0.f;
        shortcut.monospace = true;
        owner.keep(shortcut.changed.connect([this](const std::string&) { keyboard_shortcut_changed(); }));
        auto& context = row.emplace<ui::Label>("", 13.f, true);
        context.flexGrow = 1.f;
        row.semanticId = "settingsDialog/keyboardRow" + std::to_string(index);
        keyboard_rows.push_back({&command, &shortcut, &context, &row});
    }

    void select_tab(std::string_view key) {
        owner_pages->active = tab_index(key);
    }

    void keyboard_preset_changed(std::size_t index) {
        if (syncing) return;
        working.keyboard_overrides = keyboard_checkpoint;
        working.keyboard_preset = index == 1 ? "total_commander" : "browser";
        refresh_keyboard_rows();
    }

    void keyboard_shortcut_changed() {
        if (syncing) return;
        working.keyboard_overrides = changed_overrides(preset_bindings(working.keyboard_preset),
                                                       edited_keyboard_bindings());
    }

    void refresh_keyboard_rows() {
        const ScopedFlag guard(syncing);
        const auto bindings = effective_bindings(working);
        for (std::size_t index = 0; index < keyboard_rows.size(); ++index) {
            auto& row = keyboard_rows[index];
            const bool active = index < bindings.size();
            row.row->visible = active;
            if (!active) {
                row.command->semanticId = "settingsDialog/keyboard/inactive" + std::to_string(index);
                row.shortcut->semanticId = "settingsDialog/keyboard/inactiveShortcut" + std::to_string(index);
                row.context->semanticId = "settingsDialog/keyboard/inactiveContext" + std::to_string(index);
                continue;
            }
            const auto& binding = bindings[index];
            row.command->accessibleName = binding.command_id;
            row.shortcut->setText(binding.shortcut);
            row.context->accessibleName = binding.context;
            row.command->semanticId = "settingsDialog/keyboard/" + binding.command_id + "/command";
            row.shortcut->semanticId = "settingsDialog/keyboard/" + binding.command_id + "/shortcut";
            row.context->semanticId = "settingsDialog/keyboard/" + binding.command_id + "/context";
        }
    }

    std::vector<KeyBinding> edited_keyboard_bindings() const {
        std::vector<KeyBinding> bindings;
        for (const auto& row : keyboard_rows) {
            if (!row.row->visible) continue;
            bindings.push_back({row.command->accessibleName, trim_copy(row.shortcut->text()), row.context->accessibleName});
        }
        return bindings;
    }

    void refresh_rule_list() {
        std::vector<std::vector<std::string>> rows;
        rows.reserve(working.formatting_rules.size());
        for (const auto& rule : working.formatting_rules) rows.push_back({rule.name});
        rule_list->setRows(std::move(rows));
    }

    void select_rule(std::size_t row) {
        if (row >= working.formatting_rules.size()) {
            editing_rule = std::string::npos;
            rule_list->clearSelection();
            clear_rule_form();
            return;
        }
        {
            const ScopedFlag guard(syncing);
            rule_list->selectRow(row);
        }
        editing_rule = row;
        load_rule_form(working.formatting_rules[row]);
    }

    void rule_selection_changed(std::size_t row) {
        if (syncing) return;
        sync_rule_form();
        editing_rule = row;
        if (row < working.formatting_rules.size()) load_rule_form(working.formatting_rules[row]);
    }

    void clear_rule_form() {
        const ScopedFlag guard(syncing);
        rule_name->setText({});
        rule_enabled->setChecked(false);
        rule_project->select(0);
        rule_tag->setText({});
        rule_status->select(0);
        rule_priority->select(0);
        rule_title->setText({});
        rule_overdue->select(0);
        rule_foreground->setText({});
        rule_background->setText({});
        rule_bold->select(0);
        rule_italic->select(0);
        rule_strike->select(0);
    }

    std::size_t project_option_index(const std::string& id) const {
        for (std::size_t index = 0; index < projects.size(); ++index) {
            if (projects[index].id == id) return index;
        }
        return 0;
    }

    void load_rule_form(const FormattingRule& rule) {
        const ScopedFlag guard(syncing);
        rule_name->setText(rule.name);
        rule_enabled->setChecked(rule.enabled);
        rule_project->select(project_option_index(rule.project_id));
        rule_tag->setText(rule.tag);
        rule_status->select(rule.status ? index_of(status_values(), todobench::to_string(*rule.status)) : 0);
        rule_priority->select(rule.priority ? index_of(priority_values(), todobench::to_string(*rule.priority)) : 0);
        select_optional_bool(*rule_overdue, rule.overdue);
        rule_foreground->setText(rule.appearance.foreground.value_or(""));
        rule_background->setText(rule.appearance.background.value_or(""));
        select_optional_bool(*rule_bold, rule.appearance.bold);
        select_optional_bool(*rule_italic, rule.appearance.italic);
        select_optional_bool(*rule_strike, rule.appearance.strikethrough);
    }

    static const std::vector<std::string>& status_values() {
        static const std::vector<std::string> values{"Any", "todo", "in_progress", "waiting", "done", "cancelled"};
        return values;
    }

    static const std::vector<std::string>& priority_values() {
        static const std::vector<std::string> values{"Any", "none", "low", "normal", "high", "urgent"};
        return values;
    }

    FormattingRule read_rule_form() const {
        FormattingRule rule;
        rule.name = trim_copy(rule_name->text());
        rule.enabled = rule_enabled->states.checked;
        rule.project_id = projects[std::min(rule_project->currentIndex(), projects.size() - 1)].id;
        rule.tag = trim_copy(rule_tag->text());
        rule.status = selected_status(*rule_status);
        rule.priority = selected_priority(*rule_priority);
        rule.title_contains = trim_copy(rule_title->text());
        rule.overdue = optional_bool_value(*rule_overdue);
        const auto foreground = trim_copy(rule_foreground->text());
        const auto background = trim_copy(rule_background->text());
        if (!foreground.empty()) rule.appearance.foreground = foreground;
        if (!background.empty()) rule.appearance.background = background;
        rule.appearance.bold = optional_bool_value(*rule_bold);
        rule.appearance.italic = optional_bool_value(*rule_italic);
        rule.appearance.strikethrough = optional_bool_value(*rule_strike);
        return rule;
    }

    void sync_rule_form() {
        if (editing_rule >= working.formatting_rules.size()) return;
        working.formatting_rules[editing_rule] = read_rule_form();
        refresh_rule_list();
    }

    void add_rule() {
        sync_rule_form();
        FormattingRule rule;
        rule.name = "New rule";
        working.formatting_rules.push_back(std::move(rule));
        refresh_rule_list();
        select_rule(working.formatting_rules.size() - 1);
    }

    void remove_rule() {
        const auto row = rule_list->selectedRow();
        if (row >= working.formatting_rules.size()) return;
        working.formatting_rules.erase(working.formatting_rules.begin() + static_cast<std::ptrdiff_t>(row));
        editing_rule = std::string::npos;
        refresh_rule_list();
        if (!working.formatting_rules.empty()) select_rule(std::min(row, working.formatting_rules.size() - 1));
        else clear_rule_form();
    }

    void move_rule(int direction) {
        sync_rule_form();
        const auto row = rule_list->selectedRow();
        if (row >= working.formatting_rules.size()) return;
        const auto target_signed = static_cast<int>(row) + direction;
        if (target_signed < 0 || target_signed >= static_cast<int>(working.formatting_rules.size())) return;
        const auto target = static_cast<std::size_t>(target_signed);
        std::swap(working.formatting_rules[row], working.formatting_rules[target]);
        refresh_rule_list();
        select_rule(target);
    }

    void refresh_tag_table() {
        tag_table->setRows(tag_table_rows(tag_rows));
    }

    void load_tag_row(std::size_t row) {
        if (row >= tag_rows.size()) return;
        {
            const ScopedFlag guard(syncing);
            tag_name->setText(tag_rows[row].first);
            tag_color->setText(tag_rows[row].second);
        }
        update_tag_editor_state();
    }

    void tag_selection_changed(std::size_t row) {
        if (!syncing) load_tag_row(row);
    }

    void tag_text_changed(int column, const std::string& text) {
        if (syncing) return;
        const auto row = tag_table->selectedRow();
        if (row >= tag_rows.size()) return;
        if (column == 0) tag_rows[row].first = text;
        else tag_rows[row].second = text;
        refresh_tag_table();
        commit_tags();
    }

    void add_tag() {
        tag_rows.emplace_back(unique_tag_name(tag_rows), "#607d8b");
        refresh_tag_table();
        commit_tags();
        tag_table->selectRow(tag_rows.size() - 1);
        update_tag_editor_state();
    }

    void remove_tag() {
        const auto row = tag_table->selectedRow();
        if (row >= tag_rows.size()) return;
        tag_rows.erase(tag_rows.begin() + static_cast<std::ptrdiff_t>(row));
        refresh_tag_table();
        commit_tags();
        if (!tag_rows.empty()) {
            const auto selected = std::min(row, tag_rows.size() - 1);
            tag_table->selectRow(selected);
            load_tag_row(selected);
        } else {
            tag_table->clearSelection();
        }
        update_tag_editor_state();
    }

    void update_tag_editor_state() {
        const bool selected = tag_table->selectedRow() < tag_rows.size();
        tag_name->states.enabled = selected;
        tag_color->states.enabled = selected;
        tag_choose->states.enabled = selected;
        tag_remove->states.enabled = selected;
        if (!selected) {
            const ScopedFlag guard(syncing);
            tag_name->setText({});
            tag_color->setText({});
        }
    }

    void commit_general(const std::string& timezone) {
        working.workspace_name = workspace_name->text();
        working.timezone = timezone;
        working.density = density->currentIndex() == 1 ? "compact" : "comfortable";
        working.keyboard_preset = keyboard_preset->currentIndex() == 1 ? "total_commander" : "browser";
        working.task_pane_width = static_cast<int>(task_pane_width->value());
        working.toolbar_visible = toolbar_visible->states.checked;
    }

    bool validate_tags(std::string& error) {
        std::unordered_set<std::string> seen;
        for (const auto& [tag, color] : tag_rows) {
            const auto key = trim_copy(tag);
            const auto hex = trim_copy(color);
            if (key.empty() || seen.contains(key) || !valid_theme_color(hex)) {
                error = "Every tag needs a unique name and a valid #RRGGBB color.";
                return false;
            }
            seen.insert(key);
        }
        return true;
    }

    void commit_tags() {
        working.tag_colors.clear();
        for (const auto& [tag, color] : tag_rows) {
            working.tag_colors[trim_copy(tag)] = trim_copy(color);
        }
    }

    void commit_projects() {
        working.project_icons.clear();
        for (const auto& row : project_rows) {
            const auto path = trim_copy(row.path->text());
            if (!path.empty()) working.project_icons[row.id] = path;
        }
    }

    bool fail(const std::string& message, std::string_view tab) {
        error_banner->accessibleName = message;
        error_banner->visible = true;
        (void)tabs->selectKey(tab);
        return false;
    }

    bool validate_ruleset() {
        for (const auto& rule : working.formatting_rules) {
            if (!valid_rule(rule)) {
                return fail("Every formatting rule needs a name and valid #RRGGBB color values.", "rules");
            }
        }
        return true;
    }

    bool validate_keyboard(const std::vector<KeyBinding>& bindings) {
        if (!find_binding_conflicts(bindings).empty()) {
            return fail("Resolve overlapping keyboard shortcuts before applying settings.", "keyboard");
        }
        return true;
    }

    bool validate_timezone(std::string& timezone) {
        timezone = trim_copy(timezone_edit->text());
        if (!is_valid_iana_timezone(timezone)) {
            return fail("Choose a valid IANA timezone, such as America/Los_Angeles.", "general");
        }
        return true;
    }

    bool validate_tag_page() {
        std::string message;
        if (!validate_tags(message)) return fail(message, "tags");
        return true;
    }

    bool finish_login_settings() {
        std::string login_error;
        if (!set_login_item_enabled(start_at_login->states.checked, login_error)) {
            return fail(login_error.empty() ? "Unable to update start-at-login." : login_error, "general");
        }
        set_hide_to_tray_enabled(hide_to_tray->states.checked);
        return true;
    }

    bool try_apply() {
        error_banner->visible = false;
        error_banner->accessibleName.clear();
        sync_rule_form();
        if (!theme_editor->valid()) {
            return fail("Use #RRGGBB theme colors or clear fields to inherit the preset.", "appearance");
        }
        if (!validate_ruleset()) return false;
        const auto edited_bindings = edited_keyboard_bindings();
        if (!validate_keyboard(edited_bindings)) return false;
        std::string timezone;
        if (!validate_timezone(timezone)) return false;
        if (!validate_tag_page()) return false;
        commit_general(timezone);
        working.keyboard_overrides = changed_overrides(preset_bindings(working.keyboard_preset), edited_bindings);
        commit_tags();
        commit_projects();
        if (!finish_login_settings()) return false;
        const nuski::WeakRef<SettingsDialog> self(owner);
        owner.settingsApplied.emit(working);
        self.invoke([](SettingsDialog& dialog) { dialog.accept(); });
        return true;
    }
};

SettingsDialog::SettingsDialog(const Settings& initial,
                               std::unordered_map<std::string, std::string> project_names,
                               bool tray_available,
                               bool open_appearance,
                               nuski::ui::OverlayStack* overlays,
                               nuski::ThreadPool* dialog_pool)
    : nuski::ui::ModalDialog("Settings") {
    semanticId = "settingsDialog";
    impl_ = std::make_unique<Impl>(*this, initial, std::move(project_names), tray_available, overlays, dialog_pool);
    impl_->build(open_appearance);
}

SettingsDialog::~SettingsDialog() {
    detachLifetime();
}

void SettingsDialog::set_overlays(nuski::ui::OverlayStack* overlays) {
    impl_->overlays = overlays;
    if (impl_->theme_editor) impl_->theme_editor->set_overlays(overlays);
}

const Settings& SettingsDialog::working_settings() const noexcept {
    return impl_->working;
}

bool SettingsDialog::try_apply() {
    return impl_->try_apply();
}

void SettingsDialog::select_tab(std::string_view key) {
    impl_->select_tab(key);
}

void SettingsDialog::open_color_picker_for(nuski::ui::LineEdit& field, const std::string& title) {
    auto* stack = impl_->overlays ? impl_->overlays : nuski::ui::OverlayStack::ancestor(*this);
    auto* ctx = contextPtr();
    if (!stack || !ctx) return;
    const auto initial = parse_hex_color(trim_ascii(field.text())).value_or(nuski::Color{96, 125, 139, 255});
    const nuski::WeakRef<nuski::ui::LineEdit> field_ref(field);
    open_color_picker(*stack, *ctx, title, initial, [field_ref](nuski::Color picked) {
        const std::string hex = format_hex_color(picked);
        field_ref.invoke([&](nuski::ui::LineEdit& edit) { edit.setText(hex); });
    });
}

void SettingsDialog::choose_project_icon(nuski::ui::LineEdit& field) {
    auto* ctx = contextPtr();
    if (!impl_->dialog_pool || !ctx || !ctx->loop) return;
    nuski::window::FileDialogOptions options;
    options.title = "Choose project icon";
    options.filters = {{"Images", {"svg", "png", "jpg", "jpeg", "ico"}}};
    const nuski::WeakRef<nuski::ui::LineEdit> field_ref(field);
    impl_->pending_file_dialog = nuski::window::openFileDialogAsync(
        *impl_->dialog_pool, *ctx->loop, nuski::WeakRef<SettingsDialog>(*this), std::move(options),
        [field_ref](SettingsDialog&, std::vector<std::string> paths) {
            if (paths.empty()) return;
            field_ref.invoke([&](nuski::ui::LineEdit& edit) { edit.setText(paths.front()); });
        });
}

bool SettingsDialog::onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext&) {
    if (!event.pressed) return false;
    if (event.key == nuski::window::Key::Return) {
        (void)try_apply();
        return true;
    }
    if (event.key == nuski::window::Key::Escape) {
        reject();
        return true;
    }
    return false;
}

SettingsDialog& open_settings_dialog(
    nuski::ui::OverlayStack& overlays,
    nuski::ui::UiContext& ctx,
    const Settings& current,
    const std::unordered_map<std::string, std::string>& project_names,
    bool tray_available,
    bool open_appearance,
    std::function<void(Settings)> on_applied,
    nuski::ThreadPool* dialog_pool) {
    auto dialog = std::make_unique<SettingsDialog>(current, project_names, tray_available, open_appearance,
                                                   &overlays, dialog_pool);
    auto& ref = static_cast<SettingsDialog&>(overlays.push(std::move(dialog), ctx));
    if (on_applied) ref.keep(ref.settingsApplied.connect(std::move(on_applied)));
    return ref;
}

}  // namespace todobench
