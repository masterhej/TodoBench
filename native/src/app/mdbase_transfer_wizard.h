// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "storage/mdbase_transfer.h"

#include <nuski/core/signal.h>
#include <nuski/ui/overlays.h>

#include <cstddef>
#include <filesystem>
#include <memory>

namespace nuski {
class EventLoop;
class ThreadPool;
}

namespace todobench {

class MdbaseExportDialog final : public nuski::ui::ModalDialog {
public:
    explicit MdbaseExportDialog(const std::filesystem::path& workspace_root,
                                std::size_t project_count, std::size_t task_count,
                                std::size_t diagnostic_count, nuski::EventLoop* loop = nullptr,
                                nuski::ThreadPool* dialog_pool = nullptr);
    ~MdbaseExportDialog() override;

    void set_destination(const std::filesystem::path& dest);
    void start_export();
    bool is_running() const noexcept;
    void reject();
    nuski::Signal<mdbase_transfer::TransferResult> exportFinished;

    bool onKey(const nuski::ui::KeyEvent&, nuski::ui::UiContext&) override;
    Widget* hitTest(float x, float y) override;
    bool onPointer(const nuski::ui::PointerButtonEvent&, nuski::ui::UiContext&) override;
    void onDismiss(nuski::ui::UiContext&) override;

private:
    struct State;
    std::unique_ptr<State> state_;
};

class MdbaseImportWizard final : public nuski::ui::ModalDialog {
public:
    explicit MdbaseImportWizard(nuski::EventLoop* loop = nullptr,
                                nuski::ThreadPool* dialog_pool = nullptr);
    ~MdbaseImportWizard() override;

    std::filesystem::path imported_workspace_path() const;
    bool import_succeeded() const;
    bool open_imported_workspace_requested() const;
    int current_page() const noexcept;
    void set_source_path(const std::filesystem::path& path);
    void scan_source();
    void set_destination_path(const std::filesystem::path& path);
    bool go_next();
    bool go_back();
    bool is_running() const noexcept;
    void reject();
    nuski::Signal<> importCompleted;

    bool onKey(const nuski::ui::KeyEvent&, nuski::ui::UiContext&) override;
    Widget* hitTest(float x, float y) override;
    bool onPointer(const nuski::ui::PointerButtonEvent&, nuski::ui::UiContext&) override;
    void onDismiss(nuski::ui::UiContext&) override;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace todobench
