// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/markdown_diff.h"
#include "storage/history_store.h"

#include <nuski/ui/layout.h>

#include <cstddef>
#include <string>
#include <vector>

namespace nuski::ui {
class Button;
class Label;
}  // namespace nuski::ui

namespace todobench {

class MarkdownHistoryView final : public nuski::ui::FlexBox {
public:
    explicit MarkdownHistoryView();

    void set_entries(const std::vector<HistoryEntry>& entries);
    void set_current_markdown(std::string markdown);
    void select_entry(std::size_t index);
    std::size_t selected_index() const noexcept { return selected_index_; }
    std::size_t entry_count() const noexcept { return entries_.size(); }

    void set_show_diff(bool show_diff);
    bool show_diff() const noexcept { return show_diff_; }

    void set_find_query(std::string query);
    const std::string& find_query() const noexcept;
    std::size_t find_match_count() const noexcept;
    bool find_next();
    bool find_prev();

    bool has_focus_within(const nuski::ui::UiContext* ctx) const noexcept;

private:
    class HistoryListWidget;
    class HistoryViewerWidget;

    void refresh_viewer();
    void update_mode_button();

    std::vector<HistoryEntry> entries_;
    std::string current_markdown_;
    std::size_t selected_index_{std::string::npos};
    bool show_diff_{true};

    HistoryListWidget* list_{nullptr};
    nuski::ui::Label* title_label_{nullptr};
    nuski::ui::Button* mode_button_{nullptr};
    HistoryViewerWidget* viewer_{nullptr};
};

}  // namespace todobench
