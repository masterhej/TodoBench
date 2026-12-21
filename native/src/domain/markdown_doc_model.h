// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace todobench {

enum class MdBlockKind {
    Heading, Paragraph, BlockQuote, CodeFence, BulletItem, OrderedItem, TaskItem,
    Table, HorizontalRule, ImageBlock
};

enum class MdStyle : unsigned {
    None = 0, Bold = 1, Italic = 2, Strike = 4, Code = 8, Link = 16, Image = 32
};

constexpr MdStyle operator|(MdStyle a, MdStyle b) {
    return static_cast<MdStyle>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

// All ranges are half-open byte offsets into the original source. Text runs span
// their content, excluding markup. Image runs span the entire image expression.
struct MdInlineRun {
    std::size_t srcStart{}, srcEnd{};
    MdStyle style{};
    std::string url, alt;

    bool has(MdStyle flag) const {
        return (static_cast<unsigned>(style) & static_cast<unsigned>(flag)) != 0;
    }
};

struct MdTableCell {
    std::size_t srcStart{}, srcEnd{};
    std::vector<MdInlineRun> runs;
};

struct MdBlock {
    MdBlockKind kind{MdBlockKind::Paragraph};
    std::size_t srcStart{}, srcEnd{};
    std::vector<MdInlineRun> runs;
    int level{}, number{};
    bool checked{};
    std::size_t checkboxByte{std::string::npos};
    std::string language;
    std::size_t codeStart{}, codeEnd{};
    std::string alt, target;
    std::vector<MdTableCell> headers;
    std::vector<std::vector<MdTableCell>> rows;
};

// Use a parsed TaskItem's checkboxByte. Returns false for invalid markers.
bool toggle_checkbox(std::string& markdown, std::size_t checkboxByte);

struct MarkdownDocModel {
    std::string source;
    std::vector<MdBlock> blocks;

    MarkdownDocModel() = default;
    explicit MarkdownDocModel(std::string markdown);
    void load(std::string markdown);
    bool toggle_checkbox(std::size_t checkboxByte);
};

}  // namespace todobench
