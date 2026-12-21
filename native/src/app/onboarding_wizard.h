// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "storage/sample_workspaces.h"

#include <nuski/ui/overlays.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace nuski {
class ThreadPool;
}

namespace nuski::ui {
class Button;
class ComboBox;
class Label;
class LineEdit;
class RadioButton;
class StackBox;
class VirtualList;
}  // namespace nuski::ui

namespace todobench {

struct WorkspaceSetup {
    std::filesystem::path directory;
    WorkspaceRecipe recipe;
    bool open_existing{false};
};

std::string location_problem(const WorkspaceSetup& setup);

class OnboardingWizard final : public nuski::ui::ModalDialog {
public:
    using Commit = std::function<bool(const WorkspaceSetup&, std::string&)>;

    explicit OnboardingWizard(Commit commit, bool new_only = false, const std::string& notice = {},
                              nuski::ThreadPool* dialog_pool = nullptr);

    WorkspaceSetup selection() const;
    int current_page() const noexcept;
    bool go_next();
    bool go_back();
    bool finish();
    void select_workflow(std::size_t index);

    bool onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) override;

    nuski::Signal<WorkspaceSetup> completed;

private:
    void create_welcome(const std::string& notice);
    void create_workflows();
    void create_location();
    void create_preferences();
    void create_review();
    void create_buttons();
    void show_workflow();
    bool validate_location();
    void update_review();
    void update_preview();
    void update_navigation();
    void show_finish_error(const std::string& error);
    void browse_folder();
    void apply_browse_result(std::optional<std::string> path);
    int next_page() const;
    void prepare_page(int page);
    void set_page(int page);

    Commit commit_;
    nuski::ThreadPool* dialog_pool_{nullptr};
    nuski::ui::StackBox* pages_{nullptr};
    nuski::ui::RadioButton* existing_{nullptr};
    nuski::ui::VirtualList* workflows_{nullptr};
    nuski::ui::Label* description_{nullptr};
    nuski::ui::VirtualList* task_preview_{nullptr};
    nuski::ui::LineEdit* directory_{nullptr};
    nuski::ui::LineEdit* name_{nullptr};
    nuski::ui::Label* location_error_{nullptr};
    nuski::ui::ComboBox* theme_{nullptr};
    nuski::ui::ComboBox* keyboard_{nullptr};
    nuski::ui::Widget* appearance_preview_{nullptr};
    nuski::ui::Label* summary_{nullptr};
    nuski::ui::Label* finish_error_{nullptr};
    nuski::ui::Widget* finish_error_banner_{nullptr};
    nuski::ui::Button* back_button_{nullptr};
    nuski::ui::Button* next_button_{nullptr};
    nuski::ui::Button* finish_button_{nullptr};
    nuski::ui::Button* cancel_button_{nullptr};
    int current_page_{0};
    std::vector<int> history_;
};

OnboardingWizard& open_onboarding_wizard(nuski::ui::OverlayStack& overlays, nuski::ui::UiContext& ctx,
                                         OnboardingWizard::Commit commit, bool new_only = false,
                                         const std::string& notice = {},
                                         std::function<void(WorkspaceSetup)> on_completed = {},
                                         nuski::ThreadPool* dialog_pool = nullptr);

}  // namespace todobench
