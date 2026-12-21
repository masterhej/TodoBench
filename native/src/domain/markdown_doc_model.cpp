// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/markdown_doc_model.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <optional>
#include <string_view>
#include <utility>

namespace todobench {
namespace {

using View = std::string_view;
using Runs = std::vector<MdInlineRun>;
using Kind = MdBlockKind;
using Style = MdStyle;

// Parser views are always slices of the same canonical string. Only byte
// offsets and owned strings survive parsing, so moving the model is safe.
std::size_t offset(View source, View slice) {
    return static_cast<std::size_t>(slice.data() - source.data());
}

View ltrim(View s) {
    s.remove_prefix(std::min(s.size(), s.find_first_not_of(" \t")));
    return s;
}

View trim(View s) {
    s = ltrim(s);
    return s.substr(0, s.find_last_not_of(" \t") + 1);
}

bool space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool punctuation(char c) {
    return std::ispunct(static_cast<unsigned char>(c)) != 0;
}

std::size_t repeat(View s) {
    return std::min(s.size(), s.find_first_not_of(s.front()));
}

bool escaped(View s, std::size_t pos) {
    std::size_t i = pos;
    while (i > 0 && s[i - 1] == '\\') --i;
    return (pos - i) % 2 != 0;
}

struct Span {
    View markup, content;
    Style style;
    View url{};
};

std::size_t balanced_end(View s, char open, char close) {
    std::size_t depth = 1;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (s[i] == '\\') ++i;
        else if (s[i] == open) ++depth;
        else if (s[i] == close && --depth == 0) return i;
    }
    return View::npos;
}

bool valid_title(View title) {
    if (title.empty()) return true;
    if (title.size() < 2) return false;
    if (title.front() == '(') return title.back() == ')';
    return (title.front() == '"' || title.front() == '\'') && title.front() == title.back();
}

std::optional<View> destination(View body) {
    body = trim(body);
    if (body.starts_with('<')) {
        const auto end = body.find('>');
        if (end == View::npos || !valid_title(trim(body.substr(end + 1)))) return {};
        return body.substr(1, end - 1);
    }
    const auto end = body.find_first_of(" \t\r\n");
    if (end != View::npos && !valid_title(trim(body.substr(end)))) return {};
    return body.substr(0, end);
}

std::optional<Span> reference(View s) {
    const bool image = s.starts_with("![");
    const auto label = s.substr(image ? 1 : 0);
    if (!label.starts_with('[')) return {};
    const auto end = balanced_end(label, '[', ']');
    if (end == View::npos || !label.substr(end).starts_with("](")) return {};
    const auto target = label.substr(end + 1);
    const auto close = balanced_end(target, '(', ')');
    if (close == View::npos) return {};
    const auto url = destination(target.substr(1, close - 1));
    if (!url) return {};
    return Span{s.substr(0, offset(s, target) + close + 1), label.substr(1, end - 1),
                image ? Style::Image : Style::Link, *url};
}

std::optional<Span> code_span(View s, std::size_t width) {
    auto end = s.find('`', width);
    while (end != View::npos) {
        const auto count = repeat(s.substr(end));
        if (width == count) {
            auto body = s.substr(width, end - width);
            if (body.starts_with(' ') && body.ends_with(' ') && body.find_first_not_of(' ') != View::npos) {
                body = body.substr(1, body.size() - 2);
            }
            return Span{s.substr(0, end + count), body, Style::Code};
        }
        end = s.find('`', end + count);
    }
    return {};
}

struct Delimiter {
    std::size_t pos, count;
    char marker;
    bool opens, closes;
};

bool flanking(char first, char other) {
    return !space(first) && (!punctuation(first) || space(other) || punctuation(other));
}

Delimiter delimiter(View text, std::size_t pos) {
    const auto width = repeat(text.substr(pos));
    const char before = pos == 0 ? ' ' : text[pos - 1];
    const char after = pos + width == text.size() ? ' ' : text[pos + width];
    const bool left = flanking(after, before);
    const bool right = flanking(before, after);
    const bool underscore = text[pos] == '_';
    return {pos, width, text[pos], left && (!underscore || !right || punctuation(before)),
            right && (!underscore || !left || punctuation(after))};
}

bool compatible(const Delimiter& open, const Delimiter& close) {
    if (open.marker != close.marker) return false;
    if (open.marker == '~') return open.count == close.count && open.count <= 2;
    if (!open.closes && !close.opens) return true;
    return (open.count + close.count) % 3 != 0 || (open.count % 3 == 0 && close.count % 3 == 0);
}

// Consume the innermost pair first. A run like *** can close both a strong
// and an emphasis span, or close one span and open the next.
bool match_pair(View text, std::vector<Delimiter>& stack, Delimiter& close, std::vector<Span>& spans) {
    auto i = stack.size();
    while (i && !compatible(stack[i - 1], close)) --i;
    if (!i) return false;
    stack.resize(i);
    auto& open = stack.back();
    const std::size_t width = std::min(open.count, close.count) >= 2 ? 2 : 1;
    const auto style = open.marker == '~' ? Style::Strike : (width == 2 ? Style::Bold : Style::Italic);
    const auto body = open.pos + open.count;
    const auto first = body - width;
    spans.push_back({text.substr(first, close.pos + width - first), text.substr(body, close.pos - body), style});
    close.pos += width;
    close.count -= width;
    open.count -= width;
    if (!open.count) stack.pop_back();
    return true;
}

std::size_t emphasis(View text, std::size_t pos, std::vector<Delimiter>& stack, std::vector<Span>& spans) {
    auto mark = delimiter(text, pos);
    while (mark.closes && mark.count && match_pair(text, stack, mark, spans)) {}
    if (mark.opens && mark.count) stack.push_back(mark);
    return mark.pos + mark.count;
}

// Trim sentence punctuation and unmatched closing parentheses from bare URLs.
View bare_url(View s) {
    auto url = s.substr(0, s.find_first_of(" \t\r\n<>"));
    auto balance = std::count(url.begin(), url.end(), '(') - std::count(url.begin(), url.end(), ')');
    while (!url.empty()) {
        if (url.back() == ')' && balance < 0) ++balance;
        else if (View("?!.,:;*_~").find(url.back()) == View::npos) break;
        url.remove_suffix(1);
    }
    return url;
}

std::optional<Span> autolink(View text, std::size_t pos) {
    const auto s = text.substr(pos);
    const bool angled = s.starts_with('<');
    const auto body = s.substr(angled ? 1 : 0);
    if (!body.starts_with("http://") && !body.starts_with("https://")) return {};
    if (!angled && pos && !space(text[pos - 1]) && !punctuation(text[pos - 1])) return {};
    const auto url = angled ? body.substr(0, body.find_first_of(" \t\r\n<>")) : bare_url(body);
    if (url.size() <= body.find("://") + 3) return {};
    if (angled && !body.substr(url.size()).starts_with('>')) return {};
    return Span{s.substr(0, url.size() + (angled ? 2 : 0)), url, Style::Link, url};
}

std::optional<Span> special(View text, std::size_t pos, bool links, bool hasTarget) {
    const auto s = text.substr(pos);
    if (s.starts_with('\\') && s.size() > 1 && punctuation(s[1])) {
        return Span{s.substr(0, 2), s.substr(1, 1), Style::None};
    }
    if (s.starts_with('`')) return code_span(s, repeat(s));
    if (hasTarget && (s.starts_with("![") || (links && s.starts_with('[')))) return reference(s);
    if (links && (s.starts_with('<') || s.starts_with('h'))) return autolink(text, pos);
    return {};
}

std::vector<Span> inline_spans(View text, bool links) {
    std::vector<Span> spans;
    std::vector<Delimiter> stack;
    std::size_t pos = 0;
    const auto lastTarget = text.rfind("](");
    while ((pos = text.find_first_of("\\`![*_~<h", pos)) != View::npos) {
        const auto rest = text.substr(pos);
        if (rest.front() == '*' || rest.front() == '_' || rest.front() == '~') {
            pos = emphasis(text, pos, stack, spans);
        } else if (auto atom = special(text, pos, links, lastTarget != View::npos && pos < lastTarget)) {
            spans.push_back(*atom);
            pos += atom->markup.size();
        } else {
            pos += rest.front() == '`' ? repeat(rest) : 1;
        }
    }
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
        return a.markup.data() < b.markup.data();
    });
    return spans;
}

void add_run(Runs& runs, View source, View text, Style style, View url = {}, View alt = {}) {
    const auto start = offset(source, text);
    runs.push_back({start, start + text.size(), style, std::string(url), std::string(alt)});
}

struct InlineContext {
    View remaining;
    Style style;
};

// Walk paired delimiters iteratively, including deeply nested emphasis.
// Link labels are parsed once with links disabled.
void inlines(Runs& runs, View source, View text, Style style = Style::None, View url = {}, bool links = true) {
    std::vector<InlineContext> stack{{text, style}};
    const auto spans = inline_spans(text, links);
    auto next = spans.begin();
    while (!stack.empty()) {
        auto& current = stack.back();
        auto& rest = current.remaining;
        if (next == spans.end() || next->markup.data() >= rest.data() + rest.size()) {
            if (!rest.empty()) add_run(runs, source, rest, current.style, url);
            stack.pop_back();
            continue;
        }
        const auto& span = *next++;
        const auto prefix = offset(rest, span.markup);
        if (prefix) add_run(runs, source, rest.substr(0, prefix), current.style, url);
        rest.remove_prefix(prefix + span.markup.size());
        const auto combined = current.style | span.style;
        if (span.style == Style::Image) {
            add_run(runs, source, span.markup, combined, span.url, span.content);
        } else if (span.style == Style::Link && span.markup.starts_with('[') && !span.content.empty()) {
            inlines(runs, source, span.content, combined, span.url, false);
        } else if (span.style == Style::Link) {
            add_run(runs, source, span.content, combined, span.url);
        } else if (span.style == Style::Code || span.style == Style::None) {
            add_run(runs, source, span.content, combined, url);
        } else {
            stack.push_back({span.content, combined});
        }
    }
}

using Lines = std::vector<View>;

Lines split_lines(View source) {
    Lines result;
    while (!source.empty()) {
        const auto end = source.find_first_of("\r\n");
        result.push_back(source.substr(0, end));
        if (end == View::npos) break;
        source.remove_prefix(end + (source.substr(end).starts_with("\r\n") ? 2 : 1));
    }
    return result;
}

std::size_t end_of(View source, View part) {
    return offset(source, part) + part.size();
}

bool separated(View text, std::size_t length) {
    return text.size() == length || space(text[length]);
}

std::size_t heading_level(View s) {
    if (!s.starts_with('#')) return 0;
    const auto level = repeat(s);
    return level <= 6 && separated(s, level) ? level : 0;
}

View heading_text(View s, std::size_t level) {
    auto body = trim(s.substr(level));
    const auto last = body.find_last_not_of('#');
    if (last == View::npos) return body.substr(0, 0);
    if (space(body[last])) return trim(body.substr(0, last));
    return body;
}

int underline(View s) {
    s = trim(s);
    if (s.empty() || repeat(s) != s.size()) return 0;
    if (s.front() == '=') return 1;
    return s.front() == '-' ? 2 : 0;
}

bool rule(View s) {
    if (s.empty() || View("-*_").find(s.front()) == View::npos) return false;
    std::size_t count = 0;
    for (char c : s) {
        if (c == s.front()) ++count;
        else if (!space(c)) return false;
    }
    return count >= 3;
}

View fence_line(View line) {
    const auto indent = line.find_first_not_of(' ');
    return indent <= 3 ? line.substr(indent) : View{};
}

std::size_t fence_width(View line) {
    const auto s = fence_line(line);
    if (!s.starts_with('`') && !s.starts_with('~')) return 0;
    const auto n = repeat(s);
    if (n < 3 || (s.front() == '`' && s.find('`', n) != View::npos)) return 0;
    return n;
}

bool closes_fence(View line, View marker) {
    const auto s = fence_line(line);
    return s.starts_with(marker) && ltrim(s.substr(repeat(s))).empty();
}

struct ListMarker {
    Kind kind;
    View content;
    int number{};
};

std::optional<ListMarker> list_marker(View text) {
    if (text.empty()) return {};
    if (View("-*+").find(text.front()) != View::npos && separated(text, 1)) {
        return ListMarker{Kind::BulletItem, ltrim(text.substr(1))};
    }
    const auto digits = text.find_first_not_of("0123456789");
    if (digits == 0 || digits > 9 || (text[digits] != '.' && text[digits] != ')')) return {};
    if (!separated(text, digits + 1)) return {};
    int number{};
    std::from_chars(text.data(), text.data() + digits, number);
    return ListMarker{Kind::OrderedItem, ltrim(text.substr(digits + 1)), number};
}

bool checkbox(View text) {
    return text.size() >= 3 && text.front() == '[' && text[2] == ']' &&
           (text[1] == 'x' || text[1] == 'X' || text[1] == ' ') && separated(text, 3);
}

std::size_t next_pipe(View line, std::size_t start = 0) {
    auto pos = line.find('|', start);
    while (pos != View::npos && escaped(line, pos)) pos = line.find('|', pos + 1);
    return pos;
}

Lines cells(View line, std::size_t columns = 0) {
    line = ltrim(line);
    if (line.starts_with('|')) line.remove_prefix(1);
    Lines parts;
    std::size_t start = 0;
    for (auto i = next_pipe(line); i != View::npos; i = next_pipe(line, start)) {
        parts.push_back(trim(line.substr(start, i - start)));
        start = i + 1;
    }
    const auto last = trim(line.substr(start));
    // Whitespace after a pipe can fill an empty column or follow a closing pipe.
    if (!last.empty() || (start < line.size() && parts.size() < columns)) parts.push_back(last);
    return parts;
}

bool divider_cell(View cell) {
    if (cell.starts_with(':')) cell.remove_prefix(1);
    if (cell.ends_with(':')) cell.remove_suffix(1);
    return !cell.empty() && cell.find_first_not_of('-') == View::npos;
}

bool table_header(const Lines& lines, std::size_t i) {
    if (i + 1 == lines.size() || next_pipe(lines[i]) == View::npos) return false;
    const auto divider = cells(lines[i + 1]);
    return !divider.empty() && std::all_of(divider.begin(), divider.end(), divider_cell) &&
           divider.size() == cells(lines[i]).size();
}

std::vector<MdTableCell> table_row(View source, View line, Runs& runs, std::size_t columns = 0) {
    std::vector<MdTableCell> row;
    for (View cell : cells(line, columns)) {
        row.push_back({offset(source, cell), end_of(source, cell), {}});
        auto& cellRuns = row.back().runs;
        inlines(cellRuns, source, cell);
        runs.insert(runs.end(), cellRuns.begin(), cellRuns.end());
    }
    return row;
}

std::optional<Span> standalone_image(View line) {
    const auto text = trim(line);
    if (!text.starts_with("![")) return {};
    const auto image = reference(text);
    if (image && image->markup.size() == text.size()) return image;
    return {};
}

bool starts_block(View line) {
    const auto s = ltrim(line);
    return s.empty() || s.starts_with('>') || heading_level(s) || rule(s) ||
           fence_width(line) || list_marker(s) || standalone_image(s);
}

struct Parser {
    View source;
    Lines lines;
    std::size_t i{};

    std::size_t position() const {
        return i < lines.size() ? offset(source, lines[i]) : source.size();
    }

    void fence(MdBlock& block, View s, std::size_t width) {
        block.kind = Kind::CodeFence;
        const auto info = ltrim(s.substr(width));
        block.language = info.substr(0, info.find_first_of(" \t"));
        ++i;
        block.codeStart = position();
        while (i < lines.size() && !closes_fence(lines[i], s.substr(0, width))) ++i;
        block.codeEnd = position();
        if (i < lines.size()) block.srcEnd = end_of(source, lines[i++]);
        else block.srcEnd = source.size();
        if (block.codeEnd != block.codeStart) {
            add_run(block.runs, source, source.substr(block.codeStart, block.codeEnd - block.codeStart), Style::Code);
        }
    }

    void table(MdBlock& block) {
        block.kind = Kind::Table;
        block.headers = table_row(source, lines[i], block.runs);
        i += 2;
        while (i < lines.size() && next_pipe(lines[i]) != View::npos && !starts_block(lines[i])) {
            block.rows.push_back(table_row(source, lines[i++], block.runs, block.headers.size()));
        }
        block.srcEnd = end_of(source, lines[i - 1]);
    }

    void quote(MdBlock& block) {
        block.kind = Kind::BlockQuote;
        while (i < lines.size() && ltrim(lines[i]).starts_with('>')) {
            if (block.srcStart != position()) {
                add_run(block.runs, source, source.substr(block.srcEnd, position() - block.srcEnd), Style::None);
            }
            auto body = ltrim(lines[i]).substr(1);
            if (!body.empty() && space(body.front())) body.remove_prefix(1);
            inlines(block.runs, source, body);
            block.srcEnd = end_of(source, lines[i++]);
        }
    }

    void item(MdBlock& block, ListMarker marker) {
        block.kind = marker.kind;
        block.number = marker.number;
        auto body = marker.content;
        if (checkbox(body)) {
            block.kind = Kind::TaskItem;
            block.checked = body[1] != ' ';
            block.checkboxByte = offset(source, body) + 1;
            body = ltrim(body.substr(3));
        }
        ++i;
        while (i < lines.size() && !starts_block(lines[i]) && !table_header(lines, i)) {
            block.srcEnd = end_of(source, lines[i++]);
        }
        const auto start = offset(source, body);
        inlines(block.runs, source, source.substr(start, block.srcEnd - start));
    }

    void paragraph(MdBlock& block) {
        const auto start = offset(source, ltrim(lines[i++]));
        while (i < lines.size()) {
            if (const auto level = underline(lines[i])) {
                block.kind = Kind::Heading;
                block.level = level;
                break;
            }
            if (starts_block(lines[i]) || table_header(lines, i)) break;
            block.srcEnd = end_of(source, lines[i++]);
        }
        inlines(block.runs, source, source.substr(start, block.srcEnd - start));
        if (block.level) block.srcEnd = end_of(source, lines[i++]);
    }

    void single_line(MdBlock& block, View s) {
        if (const auto level = heading_level(s)) {
            block.kind = Kind::Heading;
            block.level = static_cast<int>(level);
            inlines(block.runs, source, heading_text(s, level));
        } else if (const auto image = standalone_image(s)) {
            block.kind = Kind::ImageBlock;
            block.srcStart = offset(source, image->markup);
            block.srcEnd = end_of(source, image->markup);
            block.alt = image->content;
            block.target = image->url;
            add_run(block.runs, source, image->markup, Style::Image, block.target, block.alt);
        } else {
            block.kind = Kind::HorizontalRule;
        }
        ++i;
    }

    MdBlock next() {
        MdBlock block;
        block.srcStart = position();
        block.srcEnd = end_of(source, lines[i]);
        const auto s = ltrim(lines[i]);
        if (const auto width = fence_width(lines[i])) fence(block, s, width);
        else if (s.starts_with('>')) quote(block);
        else if (heading_level(s) || rule(s) || standalone_image(s)) single_line(block, s);
        else if (const auto marker = list_marker(s)) item(block, *marker);
        else if (table_header(lines, i)) table(block);
        else paragraph(block);
        return block;
    }
};

}  // namespace

bool toggle_checkbox(std::string& markdown, std::size_t checkboxByte) {
    if (!checkboxByte || checkboxByte >= markdown.size()) return false;
    if (!checkbox(View(markdown).substr(checkboxByte - 1))) return false;
    auto& mark = markdown[checkboxByte];
    mark = mark == ' ' ? 'x' : ' ';
    return true;
}

MarkdownDocModel::MarkdownDocModel(std::string markdown) {
    load(std::move(markdown));
}

void MarkdownDocModel::load(std::string markdown) {
    source = std::move(markdown);
    blocks.clear();
    Parser parser{source, split_lines(source)};
    while (parser.i < parser.lines.size()) {
        if (ltrim(parser.lines[parser.i]).empty()) ++parser.i;
        else blocks.push_back(parser.next());
    }
}

bool MarkdownDocModel::toggle_checkbox(std::size_t checkboxByte) {
    const auto it = std::lower_bound(blocks.begin(), blocks.end(), checkboxByte,
                                     [](const MdBlock& b, std::size_t pos) { return b.srcEnd <= pos; });
    if (it == blocks.end() || it->checkboxByte != checkboxByte) return false;
    if (!todobench::toggle_checkbox(source, checkboxByte)) return false;
    it->checked = source[checkboxByte] == 'x';
    return true;
}

}  // namespace todobench
