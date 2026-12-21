// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/onboarding_wizard.h"

#include "app/theme.h"

#include <nuski/ui/text_controls.h>
#include <nuski/ui/virtual_list.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace todobench {
namespace {

using nuski::core::JsonValue;
using nuski::WeakRef;
using nuski::ui::Align;
using nuski::ui::Button;
using nuski::ui::ButtonVariant;
using nuski::ui::Direction;
using nuski::ui::FlexBox;
using nuski::ui::GridBox;
using nuski::ui::GridTrack;
using nuski::ui::Justify;
using nuski::ui::Label;
using nuski::ui::StackBox;
using nuski::ui::VirtualList;
using nuski::ui::Widget;

enum Page { Welcome = 0, Workflow = 1, Location = 2, Preferences = 3, Review = 4 };

const JsonValue* field(const JsonValue::Object& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

std::string json_text(const JsonValue::Object& object, const char* key) {
    const auto* value = field(object, key);
    if (!value) return {};
    const auto* text = value->getIf<std::string>();
    return text ? *text : std::string{};
}

const JsonValue::Array& json_array(const JsonValue::Object& object, const char* key) {
    static const JsonValue::Array empty;
    const auto* value = field(object, key);
    if (!value) return empty;
    const auto* array = value->getIf<JsonValue::Array>();
    return array ? *array : empty;
}

std::string trimmed(std::string text) {
    const auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    const auto begin = std::find_if(text.begin(), text.end(), not_space);
    const auto end = std::find_if(text.rbegin(), text.rend(), not_space).base();
    if (begin >= end) return {};
    return {begin, end};
}

Label& paragraph(FlexBox& parent, std::string text, bool secondary = false) {
    auto& label = parent.emplace<Label>(std::move(text), 14, secondary);
    label.wordWrap = true;
    label.flexShrink = 1;
    return label;
}

Widget& spacer(FlexBox& parent) {
    auto& item = parent.emplace<Widget>();
    item.flexGrow = 1;
    item.minSize = {1, 1};
    return item;
}

void add_page_heading(FlexBox& page, const std::string& title, const std::string& subtitle) {
    auto& heading = page.emplace<Label>(title, 18);
    heading.wordWrap = true;
    auto& subheading = page.emplace<Label>(subtitle, 14, true);
    subheading.wordWrap = true;
}

FlexBox& make_page(StackBox& pages, std::string semantic_id, const std::string& title,
                   const std::string& subtitle) {
    auto& page = pages.emplace<FlexBox>(Direction::Column, 10, 2);
    page.semanticId = std::move(semantic_id);
    add_page_heading(page, title, subtitle);
    return page;
}

class ErrorBanner final : public FlexBox {
public:
    explicit ErrorBanner(Label*& message) : FlexBox(Direction::Row, 12, 12) {
        role = nuski::ui::SemanticRole::Alert;
        semanticId = "setupErrorBanner";
        visible = false;
        auto& icon = emplace<Label>("!", 20);
        icon.preferred = {24, 32};
        auto& text = emplace<FlexBox>(Direction::Column, 4);
        text.flexGrow = 1;
        auto& heading = paragraph(text, "Workspace setup couldn't finish");
        heading.fontSize = 15;
        message = &paragraph(text, {});
        message->semanticId = "setupError";
        message->states.focusable = true;
    }

    void paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) override {
        ctx.fill(painter, bounds, ctx.theme.surfaceSunken, 8);
        ctx.outline(painter, bounds, ctx.theme.danger, 8);
    }
};

class AppearancePreview final : public Widget {
public:
    AppearancePreview() {
        semanticId = "appearancePreview";
        accessibleName =
            "A calm place to plan your next step.\n\nNew Task adds an item. Complete / Reopen ticks it off.";
        preferred = {0, 150};
        minSize = {0, 150};
    }

    void set_tokens(nuski::ThemeTokens tokens) { tokens_ = tokens; }

    void paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) override {
        ctx.fill(painter, bounds, tokens_.surface, 10);
        ctx.outline(painter, bounds, tokens_.border, 10);
        const auto content = nuski::ui::inset(bounds, 20, 16);
        if (content.empty()) return;
        paint_sample_text(painter, ctx, content);
    }

private:
    void paint_sample_text(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx,
                           nuski::gfx::RectF content) const {
        ctx.text(painter, {content.x, content.y, content.width, 28},
                 "A calm place to plan your next step.", tokens_.text, 15, false, false);
        const nuski::gfx::RectF button{content.x, content.y + 54, 132, 34};
        ctx.fill(painter, button, tokens_.accent, 6);
        ctx.text(painter, nuski::ui::inset(button, 10, 0), "New Task", tokens_.onAccent, 14, true);
        ctx.text(painter, {content.x, content.y + 104, content.width, 24},
                 "Complete / Reopen ticks it off.", tokens_.textSecondary, 13, false, false);
    }

    nuski::ThemeTokens tokens_{nuski::themeTokens()};
};

std::vector<VirtualList::Item> workflow_items() {
    std::vector<VirtualList::Item> items;
    for (const auto& value : sample_workflows()) {
        const auto* workflow = value.getIf<JsonValue::Object>();
        if (!workflow) continue;
        items.push_back({json_text(*workflow, "id"), json_text(*workflow, "name"), {}});
    }
    return items;
}

std::string workflow_name(const std::string& id) {
    return json_text(sample_workflow(id), "name");
}

std::vector<VirtualList::Item> task_preview_items(const JsonValue::Object& workflow) {
    std::vector<VirtualList::Item> items;
    for (const auto& value : json_array(workflow, "tasks")) {
        if (items.size() == 5) break;
        const auto* task = value.getIf<JsonValue::Object>();
        if (!task) continue;
        const auto title = json_text(*task, "title");
        items.push_back({std::to_string(items.size()), title, {}});
    }
    return items;
}

void add_fallback_preview_items(std::vector<VirtualList::Item>& items, bool tutorial) {
    if (tutorial) {
        items = {{"0", "01 Start here", {}}, {"1", "02 Edit Markdown notes", {}},
                 {"2", "03 Filter tasks", {}},      {"3", "04 Try subtasks", {}},
                 {"4", "07 Attach files and back up", {}}};
        return;
    }
    items = {{"0", "Your empty Inbox — ready for your first task", {}}};
}

std::string selected_theme_id(const nuski::ui::ComboBox& theme) {
    const auto& presets = theme_presets();
    const auto index = theme.currentIndex();
    return index < presets.size() ? presets[index].id : std::string{"system"};
}

std::string selected_keyboard_id(const nuski::ui::ComboBox& keyboard) {
    return keyboard.currentIndex() == 1 ? "total_commander" : "browser";
}

void add_form_label(GridBox& form, std::string text) {
    auto& label = form.emplace<Label>(std::move(text));
    label.minSize = {120, 34};
}

}  // namespace

std::string location_problem(const WorkspaceSetup& setup) {
    if (setup.directory.empty()) return "Choose a workspace folder.";
    if (!setup.directory.is_absolute()) return "Use a full folder path, or choose Browse.";
    std::error_code error;
    const bool exists = std::filesystem::exists(setup.directory, error);
    if (error) return error.message();
    if (setup.open_existing) {
        if (std::filesystem::is_directory(setup.directory / "projects", error)) return {};
        return "This folder does not contain a workspace. Select the folder containing settings.json and projects.";
    }
    if (setup.recipe.name.empty()) return "Give your workspace a name.";
    if (std::filesystem::is_symlink(setup.directory, error)) {
        return "Choose the actual folder rather than a symbolic link.";
    }
    if (!exists) return {};
    if (!std::filesystem::is_directory(setup.directory, error)) return "Choose a folder, not a file.";
    if (!std::filesystem::is_empty(setup.directory, error)) {
        return "This folder is not empty. Choose an empty folder, or go Back and open the existing workspace.";
    }
    return error ? error.message() : std::string{};
}

OnboardingWizard::OnboardingWizard(Commit commit, bool new_only, const std::string& notice,
                                   nuski::ThreadPool* dialog_pool)
    : nuski::ui::ModalDialog("Welcome to TodoBench"), commit_(std::move(commit)),
      dialog_pool_(dialog_pool) {
    semanticId = "onboardingWizard";
    preferred = {780, 620};
    minSize = {640, 520};
    heading.wordWrap = true;
    pages_ = &body.emplace<StackBox>();
    pages_->semanticId = "setupPages";
    pages_->flexGrow = 1;

    create_welcome(notice);
    create_workflows();
    create_location();
    create_preferences();
    create_review();
    create_buttons();

    current_page_ = new_only ? Workflow : Welcome;
    pages_->active = static_cast<std::size_t>(current_page_);
    prepare_page(current_page_);
    update_navigation();
}

void OnboardingWizard::create_welcome(const std::string& notice) {
    auto& page = make_page(*pages_, "welcomePage", "A place for what you need to do",
                           "Choose how you want to get started.");
    paragraph(page,
              "Keep a simple personal list or organise a whole project. TodoBench saves tasks and notes "
              "in a folder you control, and reopens your last workspace when you return.");
    if (!notice.empty()) paragraph(page, notice).semanticId = "startupNotice";
    auto& create = page.emplace<nuski::ui::RadioButton>(
        "Create a workspace — empty or with a sample", "workspaceSetupChoice", true);
    create.semanticId = "createWorkspaceChoice";
    existing_ = &page.emplace<nuski::ui::RadioButton>("Open a workspace I already have",
                                                      "workspaceSetupChoice", false);
    existing_->semanticId = "openExistingChoice";
    paragraph(page,
              "Next, choose a workflow and see the tasks it includes. Nothing is written until you choose "
              "Create workspace on the final page.");
    spacer(page);
}

void OnboardingWizard::create_workflows() {
    auto& page = make_page(*pages_, "workflowPage", "Choose your starting point",
                           "Editable examples for everyday life and work. Choose one, or start empty.");
    auto& row = page.emplace<FlexBox>(Direction::Row, 12);
    row.flexGrow = 1;
    workflows_ = &row.emplace<VirtualList>();
    workflows_->semanticId = "sampleWorkflows";
    workflows_->reorderable = false;
    workflows_->minSize = {220, 240};
    workflows_->preferred = {240, 300};
    workflows_->flexGrow = 2;
    workflows_->setItems(workflow_items());

    auto& preview = row.emplace<FlexBox>(Direction::Column, 8);
    preview.flexGrow = 3;
    description_ = &paragraph(preview, {});
    description_->semanticId = "sampleDescription";
    paragraph(preview, "A few tasks in this starting point:", true);
    task_preview_ = &preview.emplace<VirtualList>();
    task_preview_->semanticId = "sampleTaskPreview";
    task_preview_->reorderable = false;
    task_preview_->states.focusable = false;
    task_preview_->preferred = {300, 180};
    task_preview_->flexGrow = 1;

    keep(workflows_->selectionChanged.connect(
        WeakRef<OnboardingWizard>(*this),
        [](OnboardingWizard& wizard, const std::string&) { wizard.show_workflow(); }));
    const auto initial = workflows_->items().size() > 1 ? 1U : 0U;
    select_workflow(initial);
}

void OnboardingWizard::show_workflow() {
    const auto index = workflows_->currentIndex();
    if (index == VirtualList::none || index >= workflows_->items().size()) return;
    const auto workflow = sample_workflow(workflows_->items()[index].key);
    description_->accessibleName = json_text(workflow, "description") + "\n\n" + json_text(workflow, "features");
    auto items = task_preview_items(workflow);
    if (items.empty()) add_fallback_preview_items(items, json_text(workflow, "id") == "tutorial");
    task_preview_->setItems(std::move(items));
}

void OnboardingWizard::create_location() {
    auto& page = make_page(*pages_, "locationPage", "Choose your workspace folder",
                           "Files go directly into this folder. The workspace name is a label, not an extra subfolder.");
    auto& form = page.emplace<GridBox>(
        std::vector<GridTrack>{GridTrack::automatic(), GridTrack::fr(1)}, 10);
    form.semanticId = "workspaceLocationForm";
    add_form_label(form, "Workspace name");
    name_ = &form.emplace<nuski::ui::LineEdit>("My Tasks");
    name_->semanticId = "workspaceName";

    add_form_label(form, "Workspace folder");
    auto& folder_row = form.emplace<FlexBox>(Direction::Row, 8);
    directory_ = &folder_row.emplace<nuski::ui::LineEdit>();
    directory_->semanticId = "workspaceDirectory";
    directory_->placeholder = "Choose a folder, or enter its full path";
    directory_->flexGrow = 1;
    auto& browse = folder_row.emplace<Button>("Browse…", ButtonVariant::Tonal);
    browse.semanticId = "browseWorkspace";

    paragraph(page,
              "For a new workspace, use an empty folder or type the path of a new folder. To open existing "
              "work, select its folder containing settings.json and projects. Your files stay where you choose.");
    location_error_ = &paragraph(page, {});
    location_error_->semanticId = "workspaceLocationError";
    spacer(page);
    keep(browse.clicked.connect(WeakRef<OnboardingWizard>(*this), &OnboardingWizard::browse_folder));
    keep(name_->enterPressed.connect(WeakRef<OnboardingWizard>(*this), [](OnboardingWizard& wizard) { (void)wizard.go_next(); }));
    keep(directory_->enterPressed.connect(WeakRef<OnboardingWizard>(*this), [](OnboardingWizard& wizard) { (void)wizard.go_next(); }));
    keep(name_->escapePressed.connect(WeakRef<OnboardingWizard>(*this), &OnboardingWizard::reject));
    keep(directory_->escapePressed.connect(WeakRef<OnboardingWizard>(*this), &OnboardingWizard::reject));
}

void OnboardingWizard::create_preferences() {
    auto& page = make_page(*pages_, "preferencesPage", "Make it comfortable",
                           "These choices belong to this workspace. You can change them later in Settings.");
    auto& form = page.emplace<GridBox>(
        std::vector<GridTrack>{GridTrack::automatic(), GridTrack::fr(1)}, 10);
    form.semanticId = "setupPreferencesForm";

    std::vector<std::string> theme_labels;
    theme_labels.reserve(theme_presets().size());
    for (const auto& preset : theme_presets()) theme_labels.push_back(preset.label);
    add_form_label(form, "Theme");
    theme_ = &form.emplace<nuski::ui::ComboBox>(std::move(theme_labels), 0);
    theme_->semanticId = "setupTheme";

    add_form_label(form, "Keyboard preset");
    keyboard_ = &form.emplace<nuski::ui::ComboBox>(
        std::vector<std::string>{"Browser — familiar Ctrl+T, Ctrl+Tab and Ctrl+W",
                                 "Total Commander — function keys for task actions"},
        0);
    keyboard_->semanticId = "setupKeyboard";

    appearance_preview_ = &page.emplace<AppearancePreview>();
    paragraph(page,
              "Every action also has a visible menu or button. You don't need to learn shortcuts. Sample "
              "reminders start off; notifications are yours to enable.");
    spacer(page);
    keep(theme_->changed.connect(WeakRef<OnboardingWizard>(*this),
                                 [](OnboardingWizard& wizard, std::size_t) { wizard.update_preview(); }));
    update_preview();
}

void OnboardingWizard::create_review() {
    auto& page = make_page(*pages_, "reviewPage", "Ready when you are",
                           "Review the destination, then take your first step.");
    finish_error_banner_ = &page.emplace<ErrorBanner>(finish_error_);
    summary_ = &paragraph(page, {});
    summary_->semanticId = "setupSummary";
    paragraph(page,
              "Your first steps\n\n1. Select a task to read or edit its notes. Changes save automatically.\n"
              "2. Use New Task to capture your own work, and Complete / Reopen to finish it.\n"
              "3. Use Open tab… beside the tabs for projects and saved views.\n"
              "4. Type words in the filter to find tasks instantly.\n\n"
              "Samples are ordinary, editable tasks. Move examples to Trash when you're ready; you can restore "
              "them later. File → Export Workspace creates a backup of the whole folder.");
    spacer(page);
}

void OnboardingWizard::create_buttons() {
    back_button_ = &buttonBar.emplace<Button>("Back", ButtonVariant::Ghost);
    back_button_->semanticId = "backButton";
    next_button_ = &buttonBar.emplace<Button>("Next", ButtonVariant::Primary);
    next_button_->semanticId = "nextButton";
    finish_button_ = &buttonBar.emplace<Button>("Create workspace", ButtonVariant::Primary);
    finish_button_->semanticId = "finishButton";
    cancel_button_ = &buttonBar.emplace<Button>("Not now", ButtonVariant::Ghost);
    cancel_button_->semanticId = "cancelButton";

    keep(back_button_->clicked.connect(WeakRef<OnboardingWizard>(*this),
                                       [](OnboardingWizard& wizard) { wizard.go_back(); }));
    keep(next_button_->clicked.connect(WeakRef<OnboardingWizard>(*this),
                                       [](OnboardingWizard& wizard) { wizard.go_next(); }));
    keep(finish_button_->clicked.connect(WeakRef<OnboardingWizard>(*this),
                                         [](OnboardingWizard& wizard) { wizard.finish(); }));
    keep(cancel_button_->clicked.connect(WeakRef<OnboardingWizard>(*this),
                                         [](OnboardingWizard& wizard) { wizard.reject(); }));
}

WorkspaceSetup OnboardingWizard::selection() const {
    WorkspaceSetup result;
    result.directory = trimmed(directory_->text());
    result.open_existing = existing_->states.checked;
    result.recipe.name = trimmed(name_->text());
    if (!workflows_->value.empty()) result.recipe.workflow = workflows_->value;
    result.recipe.theme = selected_theme_id(*theme_);
    result.recipe.keyboard = selected_keyboard_id(*keyboard_);
    return result;
}

int OnboardingWizard::current_page() const noexcept {
    return current_page_;
}

int OnboardingWizard::next_page() const {
    switch (current_page_) {
    case Welcome:
        return existing_->states.checked ? Location : Workflow;
    case Workflow:
        return Location;
    case Location:
        return existing_->states.checked ? Review : Preferences;
    case Preferences:
        return Review;
    default:
        return -1;
    }
}

bool OnboardingWizard::go_next() {
    const int page = next_page();
    if (page < 0) return false;
    if (current_page_ == Location && !validate_location()) return false;
    history_.push_back(current_page_);
    set_page(page);
    return true;
}

bool OnboardingWizard::go_back() {
    if (history_.empty()) return false;
    const int page = history_.back();
    history_.pop_back();
    set_page(page);
    return true;
}

void OnboardingWizard::select_workflow(std::size_t index) {
    if (index >= workflows_->items().size()) return;
    workflows_->select(index);
    show_workflow();
}

bool OnboardingWizard::finish() {
    if (!validate_location()) {
        show_finish_error(location_error_->accessibleName);
        return false;
    }
    const auto setup = selection();
    std::string error;
    const bool committed = commit_ && commit_(setup, error);
    if (!committed) {
        show_finish_error(error);
        return false;
    }
    const WeakRef<OnboardingWizard> self(*this);
    completed.emit(setup);
    self.invoke([](OnboardingWizard& wizard) { wizard.accept(); });
    return true;
}

bool OnboardingWizard::validate_location() {
    const auto problem = location_problem(selection());
    location_error_->accessibleName = problem;
    return problem.empty();
}

void OnboardingWizard::prepare_page(int page) {
    if (page == Location) name_->states.enabled = !existing_->states.checked;
    if (page == Review) update_review();
}

void OnboardingWizard::set_page(int page) {
    current_page_ = page;
    pages_->active = static_cast<std::size_t>(page);
    prepare_page(page);
    update_navigation();
}

void OnboardingWizard::update_navigation() {
    back_button_->states.enabled = !history_.empty();
    next_button_->visible = current_page_ != Review;
    finish_button_->visible = current_page_ == Review;
    finish_button_->accessibleName = existing_->states.checked ? "Open workspace" : "Create workspace";
}

void OnboardingWizard::update_review() {
    const auto setup = selection();
    const auto action = setup.open_existing ? "Open existing workspace" : "Create workspace: " + setup.recipe.name;
    auto summary = action + "\n\nFolder: " + setup.directory.string();
    if (!setup.open_existing) {
        summary += "\n\nStarting point: " + workflow_name(setup.recipe.workflow) +
                   "\nAppearance: " + theme_->value + "\nControls: " + keyboard_->value;
    }
    summary_->accessibleName = summary + "\n\nTodoBench will reopen this workspace on your next launch.";
    finish_error_->accessibleName.clear();
    finish_error_banner_->visible = false;
    update_navigation();
}

void OnboardingWizard::update_preview() {
    const auto palette = theme_palette(selected_theme_id(*theme_), {}, system_theme_palette());
    static_cast<AppearancePreview*>(appearance_preview_)->set_tokens(theme_tokens_for(palette));
}

void OnboardingWizard::show_finish_error(const std::string& error) {
    const auto message = error.empty() ? "The workspace could not be opened. Check the folder and try again." : error;
    finish_error_->accessibleName = message;
    finish_error_banner_->visible = true;
    context().invoke([&](nuski::ui::UiContext& ctx) {
        ctx.focus(finish_error_);
        ctx.announce("Workspace setup couldn't finish", message, false);
    });
}

void OnboardingWizard::browse_folder() {
    if (!dialog_pool_) return;
    context().invoke([this](nuski::ui::UiContext& ctx) {
        if (!ctx.loop) return;
        nuski::window::FileDialogOptions options;
        options.title = "Select the workspace folder";
        options.initialDir = directory_->text();
        auto future = nuski::window::selectFolderDialogAsync(
            *dialog_pool_, *ctx.loop, WeakRef<OnboardingWizard>(*this), std::move(options),
            [](OnboardingWizard& wizard, std::optional<std::string> path) {
                wizard.apply_browse_result(std::move(path));
            });
        (void)future;
    });
}

void OnboardingWizard::apply_browse_result(std::optional<std::string> path) {
    if (path && !path->empty()) directory_->setText(std::move(*path));
    context().invoke([](nuski::ui::UiContext& ctx) {
        if (ctx.window) ctx.window->requestFrame();
    });
}

bool OnboardingWizard::onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) {
    if (!event.pressed) return false;
    if (event.key == nuski::ui::Key::Return) {
        if (current_page_ == Review) (void)finish();
        else (void)go_next();
        return true;
    }
    if (event.key == nuski::ui::Key::Escape) {
        reject();
        return true;
    }
    return nuski::ui::ModalDialog::onKey(event, ctx);
}

OnboardingWizard& open_onboarding_wizard(nuski::ui::OverlayStack& overlays, nuski::ui::UiContext& ctx,
                                         OnboardingWizard::Commit commit, bool new_only,
                                         const std::string& notice,
                                         std::function<void(WorkspaceSetup)> on_completed,
                                         nuski::ThreadPool* dialog_pool) {
    auto wizard = std::make_unique<OnboardingWizard>(std::move(commit), new_only, notice, dialog_pool);
    auto* result = wizard.get();
    if (on_completed) result->keep(result->completed.connect(std::move(on_completed)));
    return static_cast<OnboardingWizard&>(overlays.push(std::move(wizard), ctx));
}

}  // namespace todobench
