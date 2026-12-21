// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/markdown_commands.h"

#include <algorithm>
#include <utility>

namespace todobench {
namespace {

using View = std::string_view;

std::size_t boundary(View text, std::size_t offset) {
    offset = std::min(offset, text.size());
    while (offset && offset < text.size() && (text[offset] & 0xc0) == 0x80) --offset;
    if (offset && text.substr(offset - 1).starts_with("\r\n")) --offset;
    return offset;
}

struct Selection {
    View before, selected, after;

    Selection(View text, std::size_t start, std::size_t end) {
        if (start > end) std::swap(start, end);
        start = boundary(text, start);
        end = boundary(text, end);
        before = text.substr(0, start);
        selected = text.substr(start, end - start);
        after = text.substr(end);
    }

    MarkdownEdit wrap(View left, View right) const {
        const auto start = before.size() + left.size();
        std::string text(before);
        text.append(left).append(selected).append(right).append(after);
        return {std::move(text), start, start + selected.size()};
    }

    MarkdownEdit replace(View replacement) const {
        const auto pos = before.size() + replacement.size();
        return {std::string(before).append(replacement).append(after), pos, pos};
    }
};

View newline(View text) {
    const auto pos = text.find_first_of("\r\n");
    if (pos == text.npos || text[pos] == '\n') return "\n";
    return text.substr(pos).starts_with("\r\n") ? "\r\n" : "\r";
}

bool line_break(char c) {
    return c == '\n' || c == '\r';
}

MarkdownEdit prefix_lines(Selection range, View marker, bool numbered = false) {
    const auto first = range.before.find_last_of("\r\n") + 1;
    std::string result(range.before.substr(0, first));
    result.append(marker).append(range.before.substr(first));
    const auto start = result.size();
    auto remaining = range.selected;
    int number = 1;
    while (!remaining.empty()) {
        const auto pos = remaining.find_first_of("\r\n");
        if (pos == View::npos) break;
        const auto count = pos + (remaining.substr(pos).starts_with("\r\n") ? 2 : 1);
        result.append(remaining.substr(0, count));
        remaining.remove_prefix(count);
        if (remaining.empty()) break;
        if (numbered) result += std::to_string(++number) + ". ";
        else result.append(marker);
    }
    result.append(remaining);
    const auto end = result.size();
    result.append(range.after);
    return {std::move(result), start, end};
}

std::size_t leading(View text, char c) {
    return std::min(text.size(), text.find_first_not_of(c));
}

std::size_t trailing(View text, char c) {
    return text.size() - (text.find_last_not_of(c) + 1);
}

bool matches_marker(std::size_t width, View marker) {
    if (marker == "*") return width % 2 != 0;
    if (marker == "**") return width >= 2;
    return width == marker.size();
}

bool earlier_close(View body, View marker) {
    const char c = marker.front();
    for (std::size_t i = 0; i < body.size();) {
        if (body[i] == '\\') {
            i += 2;
        } else if (body[i] == c) {
            const auto width = leading(body.substr(i), c);
            if (matches_marker(width, marker)) return true;
            i += width;
        } else {
            ++i;
        }
    }
    return false;
}

bool surrounded(View left, View body, View right, View marker) {
    if (!left.ends_with(marker) || !right.starts_with(marker)) return false;
    const char c = marker.front();
    const auto open = trailing(left, c);
    const auto close = leading(right, c);
    if (open != close || trailing(left.substr(0, left.size() - open), '\\') % 2) return false;
    // Count the entire delimiter run even when the selection splits ***.
    const auto inner = leading(body, c);
    if (inner != trailing(body, c) || inner > body.size() / 2) return false;
    if (!matches_marker(open + inner, marker) || trailing(body, '\\') % 2) return false;
    return !earlier_close(body.substr(inner, body.size() - 2 * inner), marker);
}

MarkdownEdit toggle(View text, std::size_t start, std::size_t end, View marker) {
    Selection range(text, start, end);
    if (surrounded(range.before, range.selected, range.after, marker)) {
        range.before.remove_suffix(marker.size());
        range.after.remove_prefix(marker.size());
        return range.wrap({}, {});
    }
    if (range.selected.size() >= 2 * marker.size()) {
        const auto first = range.before.size() + marker.size();
        const auto last = text.size() - range.after.size() - marker.size();
        const auto body = text.substr(first, last - first);
        if (surrounded(text.substr(0, first), body, text.substr(last), marker)) {
            range.selected = body;
            return range.wrap({}, {});
        }
    }
    return range.wrap(marker, marker);
}

std::size_t longest_ticks(View text) {
    std::size_t longest = 0;
    std::size_t count = 0;
    for (char c : text) {
        count = c == '`' ? count + 1 : 0;
        longest = std::max(longest, count);
    }
    return longest;
}

MarkdownEdit inline_code(Selection range) {
    const auto text = range.selected;
    const std::string ticks(longest_ticks(text) + 1, '`');
    const bool spaces = text.starts_with(' ') && text.ends_with(' ') && text.find_first_not_of(' ') != text.npos;
    if (spaces || text.starts_with('`') || text.ends_with('`')) return range.wrap(ticks + " ", " " + ticks);
    return range.wrap(ticks, ticks);
}

std::string leading_break(const Selection& range, View eol) {
    return range.before.empty() || line_break(range.before.back()) ? "" : std::string(eol);
}

std::string trailing_break(const Selection& range, View eol) {
    return range.after.empty() || line_break(range.after.front()) ? "" : std::string(eol);
}

MarkdownEdit reference(Selection range, View prefix, View target, View label) {
    if (label.empty()) label = range.selected;
    if (label.empty() && prefix == "[") label = "text";
    std::string reference(prefix);
    reference.append(label).append("](").append(target).append(")");
    return range.replace(reference);
}

std::string table_cell(View text) {
    std::string cell;
    while (!text.empty()) {
        if (text.starts_with("\r\n")) text.remove_prefix(1);
        if (text.front() == '|') cell += '\\';
        cell += line_break(text.front()) ? ' ' : text.front();
        text.remove_prefix(1);
    }
    return cell;
}

bool adjacent(const MarkdownEdit& previous, const MarkdownEdit& next) {
    const auto a = previous.newSelEnd;
    const auto b = next.newSelEnd;
    if (a != previous.newSelStart || b != next.newSelStart) return false;
    const View oldText = previous.newMarkdown;
    const View newText = next.newMarkdown;
    if (a > oldText.size() || b > newText.size()) return false;
    const auto common = std::min(a, b);
    return oldText.substr(0, common) == newText.substr(0, common) && oldText.substr(a) == newText.substr(b);
}

}  // namespace

MarkdownEdit insert_heading(View text, std::size_t start, std::size_t end, int level) {
    return prefix_lines({text, start, end}, std::string(std::clamp(level, 1, 6), '#') + " ");
}

MarkdownEdit toggle_bold(View text, std::size_t start, std::size_t end) {
    return toggle(text, start, end, "**");
}

MarkdownEdit toggle_italic(View text, std::size_t start, std::size_t end) {
    return toggle(text, start, end, "*");
}

MarkdownEdit toggle_strikethrough(View text, std::size_t start, std::size_t end) {
    return toggle(text, start, end, "~~");
}

MarkdownEdit insert_bullets(View text, std::size_t start, std::size_t end) {
    return prefix_lines({text, start, end}, "- ");
}

MarkdownEdit insert_numbered(View text, std::size_t start, std::size_t end) {
    return prefix_lines({text, start, end}, "1. ", true);
}

MarkdownEdit insert_checklist(View text, std::size_t start, std::size_t end) {
    return prefix_lines({text, start, end}, "- [ ] ");
}

MarkdownEdit insert_quote(View text, std::size_t start, std::size_t end) {
    return prefix_lines({text, start, end}, "> ");
}

MarkdownEdit insert_code(View text, std::size_t start, std::size_t end) {
    const Selection range(text, start, end);
    const auto body = range.selected;
    if (!body.empty() && body.find_first_of("\r\n") == View::npos) return inline_code(range);
    const auto eol = newline(text);
    const std::string fence(std::max<std::size_t>(3, longest_ticks(body) + 1), '`');
    auto left = leading_break(range, eol) + fence;
    left.append(eol);
    std::string right;
    if (body.empty() || !line_break(body.back())) right.append(eol);
    return range.wrap(left, right + fence + trailing_break(range, eol));
}

MarkdownEdit insert_link(View text, std::size_t start, std::size_t end, View url, View label) {
    return reference({text, start, end}, "[", url, label);
}

MarkdownEdit insert_image(View text, std::size_t start, std::size_t end, View target, View alt) {
    return reference({text, start, end}, "![", target, alt);
}

MarkdownEdit insert_table(View text, std::size_t start, std::size_t end) {
    const Selection range(text, start, end);
    const auto eol = newline(text);
    auto table = leading_break(range, eol);
    table.append("| Column | Column |").append(eol).append("| --- | --- |").append(eol);
    table.append("| ").append(table_cell(range.selected)).append(" |  |").append(eol).append("|  |  |");
    return range.replace(table + trailing_break(range, eol));
}

MarkdownUndoStack::MarkdownUndoStack(MarkdownEdit initial, std::size_t maxDepth) : maxDepth_(maxDepth) {
    reset(std::move(initial));
}

void MarkdownUndoStack::reset(MarkdownEdit initial) {
    history_.clear();
    history_.push_back(std::move(initial));
    index_ = 0;
    typing_ = false;
}

void MarkdownUndoStack::push(MarkdownEdit next, bool typing, Clock::time_point now) {
    if (current().newMarkdown == next.newMarkdown) {
        history_[index_] = std::move(next);
        typing_ = false;
        return;
    }
    history_.resize(index_ + 1);
    const bool recent = now >= last_ && now - last_ <= std::chrono::milliseconds(500);
    if (typing && typing_ && recent && adjacent(current(), next)) {
        history_[index_] = std::move(next);
    } else {
        history_.push_back(std::move(next));
        if (index_ == maxDepth_) history_.pop_front();
        else ++index_;
    }
    typing_ = typing;
    last_ = now;
}

bool MarkdownUndoStack::can_undo() const { return index_ != 0; }
bool MarkdownUndoStack::can_redo() const { return index_ + 1 < history_.size(); }
const MarkdownEdit& MarkdownUndoStack::current() const { return history_[index_]; }

const MarkdownEdit& MarkdownUndoStack::undo() {
    typing_ = false;
    if (can_undo()) --index_;
    return current();
}

const MarkdownEdit& MarkdownUndoStack::redo() {
    typing_ = false;
    if (can_redo()) ++index_;
    return current();
}

}  // namespace todobench
