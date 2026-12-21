// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>

namespace todobench {

struct MarkdownEdit {
    std::string newMarkdown;
    std::size_t newSelStart{}, newSelEnd{};
};

// Selections use UTF-8 byte offsets. Line commands affect each touched line.
MarkdownEdit insert_heading(std::string_view markdown, std::size_t start, std::size_t end, int level = 2);
MarkdownEdit toggle_bold(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit toggle_italic(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit toggle_strikethrough(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_bullets(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_numbered(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_checklist(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_quote(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_code(std::string_view markdown, std::size_t start, std::size_t end);
MarkdownEdit insert_link(std::string_view markdown, std::size_t start, std::size_t end,
                         std::string_view url = "url", std::string_view label = {});
MarkdownEdit insert_image(std::string_view markdown, std::size_t start, std::size_t end,
                          std::string_view target = "assets/image.png", std::string_view alt = {});
MarkdownEdit insert_table(std::string_view markdown, std::size_t start, std::size_t end);

class MarkdownUndoStack {
public:
    using Clock = std::chrono::steady_clock;
    // maxDepth counts undo steps in addition to the current edit. Zero disables undo.
    explicit MarkdownUndoStack(MarkdownEdit initial = {}, std::size_t maxDepth = 256);
    void reset(MarkdownEdit initial);
    // Only adjacent typing edits within 500 ms can merge. Commands default to separate steps.
    void push(MarkdownEdit next, bool typing = false, Clock::time_point now = Clock::now());
    bool can_undo() const;
    bool can_redo() const;
    const MarkdownEdit& current() const;
    const MarkdownEdit& undo();
    const MarkdownEdit& redo();

private:
    std::deque<MarkdownEdit> history_;
    std::size_t maxDepth_;
    std::size_t index_{};
    Clock::time_point last_{};
    bool typing_{};
};

}  // namespace todobench
