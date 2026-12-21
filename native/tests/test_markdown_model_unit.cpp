// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/markdown_commands.h"
#include "domain/markdown_diff.h"
#include "domain/markdown_doc_model.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string_view>

using namespace todobench;

namespace {

using Kind = MdBlockKind;
using Style = MdStyle;
using View = std::string_view;

void check(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << " check failed\n";
        std::exit(1);
    }
}

View bytes(View text, const auto& part) {
    check(part.srcStart <= part.srcEnd);
    check(part.srcEnd <= text.size());
    return text.substr(part.srcStart, part.srcEnd - part.srcStart);
}

void ranges(const MarkdownDocModel& model) {
    std::size_t previous = 0;
    for (const auto& block : model.blocks) {
        check(block.srcStart >= previous);
        check(!bytes(model.source, block).empty());
        previous = block.srcStart;
        for (const auto& run : block.runs) {
            check(run.srcStart >= previous);
            check(run.srcEnd <= block.srcEnd);
            bytes(model.source, run);
            previous = run.srcEnd;
        }
        previous = block.srcEnd;
    }
}

void blocks() {
    const std::string text =
        "## Café **猫** ##  \r\n\r\nfirst  \r\nsecond\r\n> *quote*\r\n> more\r\n"
        "- bullet\r\n12. numbered\r\n+ [ ] task  \r\n* [x] done\r\n***\r\n"
        "  ![alt](assets/a(b).png)  \r\n\r\n```cpp title\r\na **b**  \r\n```\r\n";
    MarkdownDocModel model(text);
    check(model.source == text);
    model.load(model.source);
    check(model.source == text);
    ranges(model);
    const auto& b = model.blocks;
    check(b.size() == 10);
    check(b[0].kind == Kind::Heading && b[0].level == 2);
    check(bytes(text, b[0].runs.at(1)) == "猫");
    check(b[0].runs[1].has(Style::Bold));
    check(b[1].kind == Kind::Paragraph && bytes(text, b[1]) == "first  \r\nsecond");
    check(b[2].kind == Kind::BlockQuote && b[2].runs.at(0).has(Style::Italic));
    check(b[3].kind == Kind::BulletItem);
    check(b[4].kind == Kind::OrderedItem && b[4].number == 12);
    check(b[5].kind == Kind::TaskItem && !b[5].checked);
    check(b[6].kind == Kind::TaskItem && b[6].checked);
    check(b[7].kind == Kind::HorizontalRule);
    check(b[8].kind == Kind::ImageBlock && bytes(text, b[8]) == "![alt](assets/a(b).png)");
    check(b[8].target == "assets/a(b).png" && b[8].alt == "alt");
    check(b[9].kind == Kind::CodeFence && b[9].language == "cpp");
    check(text.substr(b[9].codeStart, b[9].codeEnd - b[9].codeStart) == "a **b**  \r\n");
    check(b[9].runs.at(0).style == Style::Code);
}

void checkboxes() {
    const std::string text = "é\r\n- [ ] hello  \r\n1) [X] x\r\n";
    MarkdownDocModel model(text);
    const auto pos = model.blocks.at(1).checkboxByte;
    check(pos == text.find("[ ]") + 1);
    check(model.toggle_checkbox(pos));
    auto expected = text;
    expected[pos] = 'x';
    check(model.source == expected && model.blocks[1].checked);
    check(toggle_checkbox(expected, pos));
    check(expected == text);
    check(model.toggle_checkbox(pos));
    check(model.source == text);
    check(model.toggle_checkbox(model.blocks.at(2).checkboxByte));
    check(!model.blocks[2].checked);
    check(!model.toggle_checkbox(pos + 1));
    check(!toggle_checkbox(expected, 0));
    check(!toggle_checkbox(expected, text.find("hello") - 1));
    check(!toggle_checkbox(expected, View::npos));
    check(expected == text);

    model.load("- [ ]");
    ranges(model);
    const auto last = model.blocks.at(0).checkboxByte;
    check(last == 3);
    check(model.toggle_checkbox(last) && model.source == "- [x]");
    check(model.toggle_checkbox(last) && model.source == "- [ ]");
}

void inline_runs() {
    const std::string text =
        "**one *two* ~~three~~** and ``a`b`` [**name**](https://a/b(c) \"title\") ![猫](a.png)";
    MarkdownDocModel model(text);
    ranges(model);
    const auto& r = model.blocks.at(0).runs;
    check(r.at(0).style == Style::Bold);
    check(r.at(1).style == (Style::Bold | Style::Italic));
    check(bytes(text, r[1]) == "two");
    check(r.at(3).style == (Style::Bold | Style::Strike));
    check(bytes(text, r[3]) == "three");
    check(r.at(5).style == Style::Code && bytes(text, r[5]) == "a`b");
    check(r.at(7).style == (Style::Bold | Style::Link));
    check(r[7].url == "https://a/b(c)" && bytes(text, r[7]) == "name");
    check(r.at(9).style == Style::Image && r[9].alt == "猫");
    check(bytes(text, r[9]) == "![猫](a.png)" && r[9].url == "a.png");
    model.load("***both*** \\*literal\\* snake_case_here");
    ranges(model);
    check(model.blocks.at(0).runs.at(0).style == (Style::Italic | Style::Bold));
    check(model.blocks[0].runs.back().style == Style::None);
    model.load("<https://a/b> and (http://b/c(d)). [](url)");
    ranges(model);
    const auto& links = model.blocks.at(0).runs;
    check(links.at(0).url == "https://a/b");
    check(links.at(2).url == "http://b/c(d)");
    check(links.back().url == "url" && bytes(model.source, links.back()).empty());
}

void tables() {
    const std::string text = "| **A** | B |\r\n| :--- | ---: |\r\n| a\\|b | [α](u) |\r\n c |  \r\n\r\nend";
    MarkdownDocModel model(text);
    ranges(model);
    const auto& t = model.blocks.at(0);
    check(t.kind == Kind::Table && t.headers.size() == 2);
    check(bytes(text, t.headers[0]) == "**A**");
    check(t.headers[0].runs.at(0).style == Style::Bold);
    check(t.rows.size() == 2 && t.rows.at(0).size() == 2);
    check(bytes(text, t.rows[0][0]) == "a\\|b");
    check(t.rows[0][1].runs.at(0).url == "u");
    check(bytes(text, t.rows[0][1].runs[0]) == "α");
    check(t.rows[1].size() == 2);
    check(bytes(text, t.rows[1][0]) == "c");
    check(bytes(text, t.rows[1][1]).empty() && t.rows[1][1].runs.empty());
    check(t.rows[1][1].srcEnd == t.srcEnd);
    check(model.blocks.at(1).kind == Kind::Paragraph);

    model.load("foo\\|bar\n---\n");
    ranges(model);
    check(model.source == "foo\\|bar\n---\n");
    check(model.blocks.size() == 1 && model.blocks[0].kind == Kind::Heading);
    check(model.blocks[0].level == 2);
    model.load("foo\\|bar | baz\n--- | ---\na | b |  \n");
    ranges(model);
    check(model.blocks.at(0).headers.size() == 2);
    check(model.blocks[0].rows.at(0).size() == 2);
}

void fence_indentation() {
    for (const auto* text : {"    ```cpp\n# next", "before\n    ~~~\n# next", "\t```\n# next"}) {
        const MarkdownDocModel model(text);
        check(model.source == text);
        ranges(model);
        check(model.blocks.size() == 2);
        check(model.blocks[0].kind == Kind::Paragraph);
        check(model.blocks[1].kind == Kind::Heading);
    }
    const MarkdownDocModel model("   ```cpp\n    ```\n   ```\n# next");
    ranges(model);
    const auto& fence = model.blocks.at(0);
    check(fence.kind == Kind::CodeFence && fence.language == "cpp");
    check(bytes(model.source, fence.runs.at(0)) == "    ```\n");
    check(model.blocks.at(1).kind == Kind::Heading);
}

void edge_cases() {
    MarkdownDocModel model;
    for (int n = 1; n <= 6; ++n) {
        model.load(std::string(n, '#') + " H");
        check(model.blocks.at(0).level == n);
    }
    model.load("Title\n===\n\n~~~js\na\n");
    ranges(model);
    check(model.blocks.at(0).level == 1);
    check(model.blocks.at(1).codeEnd == model.source.size());
    for (const auto* text : {"", "\r\n ", "#", ">", "-", "1.", "1234567890.", "[]()", "![", "[x](",
                             "___x___", "[a](<", "a\r\nb", "```", "```\n```", "||\n|-|", "~~", "a **b* c"}) {
        model.load(text);
        ranges(model);
        check(model.source == text);
    }
}

void expect(const MarkdownEdit& edit, View text) {
    check(edit.newMarkdown == text);
    check(edit.newSelStart <= edit.newSelEnd);
    check(edit.newSelEnd <= text.size());
}

void empty_commands() {
    expect(insert_heading("", 0, 0), "## ");
    expect(toggle_bold("", 0, 0), "****");
    expect(toggle_italic("", 0, 0), "**");
    expect(toggle_strikethrough("", 0, 0), "~~~~");
    expect(insert_bullets("", 0, 0), "- ");
    expect(insert_numbered("", 0, 0), "1. ");
    expect(insert_checklist("", 0, 0), "- [ ] ");
    expect(insert_quote("", 0, 0), "> ");
    expect(insert_code("", 0, 0), "```\n\n```");
    expect(insert_link("", 0, 0), "[text](url)");
    expect(insert_image("", 0, 0), "![](assets/image.png)");
    const auto table = insert_table("", 0, 0);
    check(table.newMarkdown.starts_with("| Column | Column |"));
    const MarkdownDocModel model(table.newMarkdown);
    check(model.blocks.at(0).rows.size() == 2 && model.blocks[0].headers.size() == 2);
}

void selected_commands() {
    expect(insert_heading("abc", 0, 3, 6), "###### abc");
    const auto bold = toggle_bold("important", 0, 9);
    expect(bold, "**important**");
    expect(toggle_bold(bold.newMarkdown, bold.newSelStart, bold.newSelEnd), "important");
    expect(toggle_italic("a猫b", 4, 1), "a*猫*b");
    expect(toggle_italic("*abc*", 0, 5), "abc");
    expect(toggle_strikethrough("x", 0, 1), "~~x~~");
    expect(toggle_strikethrough("~~x~~", 2, 3), "x");
    expect(insert_bullets("a\nb\nc", 0, 4), "- a\n- b\nc");
    expect(insert_numbered("a\r\nb", 0, 4), "1. a\r\n2. b");
    expect(insert_checklist("a\nb", 0, 3), "- [ ] a\n- [ ] b");
    expect(insert_quote("a\nb", 0, 3), "> a\n> b");
    expect(insert_code("fn", 0, 2), "`fn`");
    expect(insert_code("a`b", 0, 3), "``a`b``");
    expect(insert_code("a\r\nb", 0, 4), "```\r\na\r\nb\r\n```");
    expect(insert_link("abc", 0, 3, "u"), "[abc](u)");
    expect(insert_link("abc", 0, 3, "u", "name"), "[name](u)");
    expect(insert_image("abc", 0, 3, "a.png"), "![abc](a.png)");
    check(insert_table("a|b", 0, 3).newMarkdown.find("a\\|b") != View::npos);
    expect(toggle_bold("猫", 1, 999), "**猫**");
}

void toggle_spans() {
    expect(toggle_bold("**a** and **b**", 0, 15), "****a** and **b****");
    expect(toggle_bold("**a** and **b**", 2, 13), "****a** and **b****");
    expect(toggle_italic("*a* and *b*", 0, 11), "**a* and *b**");
    expect(toggle_italic("*a* and *b*", 1, 10), "**a* and *b**");
    expect(toggle_strikethrough("~~a~~ and ~~b~~", 0, 15), "~~~~a~~ and ~~b~~~~");
    expect(toggle_strikethrough("~~a~~ and ~~b~~", 2, 13), "~~~~a~~ and ~~b~~~~");
    expect(toggle_italic("**a*", 0, 4), "***a**");
    expect(toggle_italic("*a**", 0, 4), "**a***");
    expect(toggle_italic("**a*", 2, 3), "***a**");
    expect(toggle_italic("*a**", 1, 2), "**a***");
    expect(toggle_bold("**a*", 0, 4), "****a***");
    expect(toggle_bold("***a**", 0, 6), "*****a****");
    expect(toggle_italic("**a**", 0, 5), "***a***");
    expect(toggle_italic("***a***", 0, 7), "**a**");
    expect(toggle_bold("***a***", 3, 4), "*a*");
    expect(toggle_italic("*a **b** c*", 0, 11), "a **b** c");
    expect(toggle_italic("*a\\*b*", 0, 6), "a\\*b");
}

void toolbar_sequence() {
    auto edit = insert_heading("", 0, 0);
    auto apply = [&edit](auto command) {
        edit = command(edit.newMarkdown, edit.newSelStart, edit.newSelEnd);
    };
    for (auto cmd : {toggle_bold, toggle_italic, toggle_strikethrough, insert_bullets, insert_numbered,
                     insert_checklist, insert_quote, insert_code}) apply(cmd);
    edit = insert_link(edit.newMarkdown, edit.newSelStart, edit.newSelEnd);
    edit = insert_image(edit.newMarkdown, edit.newSelStart, edit.newSelEnd);
    apply(insert_table);
    for (const auto* token : {"## ", "**", "~~", "1. ", "- [ ] ", "> ", "```", "](url)",
                              "![](assets/image.png)", "| Column |"}) {
        check(edit.newMarkdown.find(token) != View::npos);
    }
}

void undo_history() {
    using namespace std::chrono_literals;
    MarkdownUndoStack stack;
    const auto now = MarkdownUndoStack::Clock::time_point{};
    stack.push({"a", 1, 1}, true, now);
    stack.push({"a猫", 4, 4}, true, now + 20ms);
    stack.push({"a猫b", 5, 5}, true, now + 1s);
    expect(stack.undo(), "a猫");
    check(stack.current().newSelEnd == 4);
    expect(stack.undo(), "");
    check(!stack.can_undo());
    expect(stack.redo(), "a猫");
    stack.push(toggle_bold("a猫", 0, 4));
    check(!stack.can_redo());
    expect(stack.undo(), "a猫");
    expect(stack.redo(), "**a猫**");
    stack.reset({"x", 0, 1});
    check(!stack.can_undo() && !stack.can_redo());

    stack.reset({"ab", 2, 2});
    stack.push({"abc", 3, 3}, true, now);
    stack.push({"xabc", 1, 1}, true, now + 10ms);
    expect(stack.undo(), "abc");
    check(stack.current().newSelEnd == 3);
    expect(stack.undo(), "ab");
}

void undo_depth() {
    MarkdownUndoStack stack({}, 2);
    stack.push({"a", 1, 1});
    stack.push({"b", 1, 1});
    stack.push({"c", 1, 1});
    expect(stack.undo(), "b");
    expect(stack.undo(), "a");
    check(!stack.can_undo());
    expect(stack.redo(), "b");
    stack.push({"d", 1, 1});
    check(!stack.can_redo());
    expect(stack.undo(), "b");
    expect(stack.undo(), "a");

    MarkdownUndoStack disabled({}, 0);
    disabled.push({"latest", 6, 6});
    check(!disabled.can_undo() && !disabled.can_redo());
    expect(disabled.current(), "latest");

    MarkdownUndoStack defaults;
    for (int i = 1; i <= 257; ++i) defaults.push({std::to_string(i)});
    for (int i = 256; i >= 1; --i) expect(defaults.undo(), std::to_string(i));
    check(!defaults.can_undo());
}

std::string as_lines(View word) {
    std::string result;
    for (char c : word) {
        result += c;
        result += '\n';
    }
    return result;
}

// Independent edit distance for small inputs, counting replacements as two edits.
std::size_t edit_distance(View a, View b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) row[j] = j;
    for (char c : a) {
        auto diagonal = row[0]++;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const auto prior = row[j];
            row[j] = c == b[j - 1] ? diagonal : 1 + std::min(row[j], row[j - 1]);
            diagonal = prior;
        }
    }
    return row.back();
}

std::size_t verify_diff(View a, View b) {
    const auto diff = markdown_diff(as_lines(a), as_lines(b));
    std::string oldText, newText;
    std::size_t edits = 0;
    for (const auto& line : diff) {
        if (line.kind != DiffKind::Added) oldText += line.text;
        if (line.kind != DiffKind::Removed) newText += line.text;
        check(line.oldLine == (line.kind == DiffKind::Added ? 0 : oldText.size()));
        check(line.newLine == (line.kind == DiffKind::Removed ? 0 : newText.size()));
        if (line.kind != DiffKind::Equal) ++edits;
    }
    check(oldText == a && newText == b);
    return edits;
}

void diffs() {
    check(markdown_diff("", "").empty());
    check(verify_diff("abc", "abc") == 0);
    check(verify_diff("", "abc") == 3);
    check(verify_diff("abc", "") == 3);
    const auto diff = markdown_diff("a\r\n\r\nb", "a\n\nc");
    check(diff.size() == 4);
    check(diff[1].text.empty() && diff[1].kind == DiffKind::Equal);
    check(diff[2].kind == DiffKind::Removed && diff[3].kind == DiffKind::Added);
    std::vector<std::string> words{""};
    for (std::size_t i = 0; i < 15; ++i) {
        words.push_back(words[i] + "a");
        words.push_back(words[i] + "b");
    }
    for (const auto& a : words) {
        for (const auto& b : words) check(verify_diff(a, b) == edit_distance(a, b));
    }
    check(verify_diff(std::string(1000, 'a') + "x", "x" + std::string(1000, 'b')) == 2000);
    check(verify_diff(std::string(1001, 'a') + "x", "x" + std::string(1001, 'b')) == 2004);
    check(verify_diff("", std::string(2500, 'x')) == 2500);
}

}  // namespace

int main() {
    blocks();
    checkboxes();
    inline_runs();
    tables();
    fence_indentation();
    edge_cases();
    empty_commands();
    selected_commands();
    toggle_spans();
    toolbar_sequence();
    undo_history();
    undo_depth();
    diffs();
}
