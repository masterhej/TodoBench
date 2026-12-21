// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/onboarding_wizard.h"
#include "storage/workspace_store.h"
#include <nuski/ui/virtual_list.h>
#include <nuski/agent/test_harness.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/text_controls.h>
#include <cstdlib>
#include <fstream>
#include <nuski/gfx/image.h>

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

using nuski::gfx::Image;
static Image straight_image(const nuski::gfx::SoftwareBackend& frame) {
    auto bytes = frame.pixels();
    Image result{frame.width(), frame.height(), {bytes.begin(), bytes.end()}};
    auto& pixels = result.pixels;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        if (frame.format() == nuski::gfx::FramebufferFormat::BGRA8)
            std::swap(pixels[i], pixels[i + 2]);
        unsigned alpha = pixels[i + 3];
        for (unsigned c = 0; c < 3; ++c)
            pixels[i + c] = alpha ? std::min(255u, (pixels[i + c] * 255u + alpha / 2) / alpha) : 0;
    }
    return result;
}
static void screenshot(AgentHarness& host, const std::string& name) {
    TB_VERIFY(host.settle());
    const char* folder = std::getenv("TODOBENCH_ONBOARDING_SCREENSHOTS");
    if (!folder || !*folder)
        return;
    std::filesystem::create_directories(folder);
    auto data = nuski::gfx::encodePng(straight_image(host.bridge().pixels()));
    TB_VERIFY(!data.empty());
    std::ofstream out(std::filesystem::path(folder) / name, std::ios::binary);
    TB_VERIFY(out.write(reinterpret_cast<const char*>(data.data()), data.size()));
}

namespace {
struct Setup {
    tb::test::TempDir temp;
    std::vector<WorkspaceSetup> commits;
    std::string failure;
    AgentHarness host;
    OnboardingWizard& wizard;
    explicit Setup(bool new_only = true)
        : host(std::make_unique<OnboardingWizard>(
                   [this](const WorkspaceSetup& setup, std::string& error) {
                       commits.push_back(setup);
                       error = failure;
                       return error.empty();
                   },
                   new_only),
               load_test_font(), 1000, 760),
          wizard(dynamic_cast<OnboardingWizard&>(host.root())) {
        TB_VERIFY(host.settle());
    }
    void destination() {
        TB_VERIFY(wizard.go_next());
        TB_COMPARE(wizard.current_page(), 2);
        control<ui::LineEdit>(wizard, "workspaceDirectory").setText(temp.path().string());
        control<ui::LineEdit>(wizard, "workspaceName").setText("My practice workspace");
    }
    void finish() {
        TB_COMPARE(wizard.current_page(), 4);
        TB_VERIFY(commits.empty());
        control<ui::Button>(wizard, "finishButton").clicked.emit();
        TB_COMPARE(commits.size(), 1u);
    }
};
} // namespace
TB_TEST(samplePreviewMatchesSelection) {
    Setup s;
    auto& w = s.wizard;
    TB_COMPARE(control<ui::VirtualList>(w, "sampleWorkflows").items().size(), 8u);
    w.select_workflow(5);
    TB_COMPARE(w.selection().recipe.workflow, "client");
    TB_VERIFY(
        control<ui::VirtualList>(w, "sampleTaskPreview").items().at(0).title.find("Northline Plastering") !=
        std::string::npos);
    TB_VERIFY(control(w, "sampleDescription").accessibleName.find("20 tasks") != std::string::npos);
}
TB_TEST(finishCommitsChosenRecipe) {
    Setup s;
    s.wizard.select_workflow(6);
    s.destination();
    TB_VERIFY(s.wizard.go_next());
    control<ui::ComboBox>(s.wizard, "setupTheme").select(1);
    control<ui::ComboBox>(s.wizard, "setupKeyboard").select(1);
    TB_VERIFY(s.wizard.go_next());
    s.finish();
    const auto& actual = s.commits.front();
    TB_COMPARE(actual.recipe.workflow, "launch");
    TB_COMPARE(actual.recipe.theme, "light");
    TB_COMPARE(actual.recipe.keyboard, "total_commander");
    TB_COMPARE(actual.directory, s.temp.path());
}
TB_TEST(cancellationWritesNothing) {
    Setup s;
    s.destination();
    s.wizard.reject();
    TB_VERIFY(s.commits.empty());
    TB_VERIFY(std::filesystem::is_empty(s.temp.path()));
}
TB_TEST(rejectsNonemptyDestination) {
    Setup s;
    std::ofstream(s.temp.path() / "keep.txt") << "keep";
    s.destination();
    TB_VERIFY(!s.wizard.go_next());
    TB_COMPARE(s.wizard.current_page(), 2);
    TB_VERIFY(control(s.wizard, "workspaceLocationError").accessibleName.find("not empty") !=
              std::string::npos);
}
TB_TEST(existingWorkspaceSkipsSampleAndPreferences) {
    Setup s(false);
    auto root = s.temp.path() / "existing";
    TB_COMPARE(WorkspaceStore::create_workspace(root, "Existing").status, SaveStatus::Saved);
    control<ui::RadioButton>(s.wizard, "openExistingChoice").setChecked(true);
    TB_VERIFY(s.wizard.go_next());
    TB_COMPARE(s.wizard.current_page(), 2);
    control<ui::LineEdit>(s.wizard, "workspaceDirectory").setText(root.string());
    TB_VERIFY(s.wizard.go_next());
    s.finish();
    TB_VERIFY(s.commits.front().open_existing);
}
TB_TEST(failedCreationKeepsWizardOpen) {
    Setup s;
    s.failure = "Disk is full";
    s.destination();
    TB_VERIFY(s.wizard.go_next());
    TB_VERIFY(s.wizard.go_next());
    TB_VERIFY(s.host.settle());
    s.finish();
    screenshot(s.host, "creation-error.png");
    TB_VERIFY(s.wizard.visible);
    auto& error = control(s.wizard, "setupError");
    TB_COMPARE(error.accessibleName, s.failure);
    TB_VERIFY(error.visible && control(s.wizard, "setupErrorBanner").visible);
    TB_COMPARE(s.host.context().focused(), &error);
}
TB_TEST(rendersPages) {
    Setup s(false);
    control<ui::LineEdit>(s.wizard, "workspaceDirectory").setText(s.temp.path().string());
    for (int page = 0; page < 5; ++page) {
        TB_COMPARE(s.wizard.current_page(), page);
        screenshot(s.host, "page-" + std::to_string(page) + ".png");
        if (page == 1) {
            auto& list = control<ui::VirtualList>(s.wizard, "sampleWorkflows");
            auto selected = list.currentIndex();
            for (size_t i = 0; i < list.items().size(); ++i) {
                s.wizard.select_workflow(i);
                screenshot(s.host, "workflow-" + std::to_string(i) + ".png");
            }
            s.wizard.select_workflow(selected);
        }
        if (page < 4)
            TB_VERIFY(s.wizard.go_next());
    }
}
TB_TEST(enterAdvancesAndOnlyFinishesOnReview) {
    Setup s(false);
    control<ui::LineEdit>(s.wizard, "workspaceDirectory").setText(s.temp.path().string());
    ui::KeyEvent enter;
    enter.key = ui::Key::Return;
    enter.pressed = true;
    for (int page = 0; page <= 4; ++page) {
        TB_COMPARE(s.wizard.current_page(), page);
        TB_VERIFY(s.commits.empty());
        TB_VERIFY(s.wizard.onKey(enter, s.host.context()));
    }
    TB_COMPARE(s.commits.size(), 1u);
    TB_VERIFY(!s.wizard.visible);
}
TB_TEST_MAIN()
