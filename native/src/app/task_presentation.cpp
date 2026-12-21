// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/task_presentation.h"

#include "domain/formatting_rules.h"
#include "domain/time_types.h"

#include <nuski/gfx/image.h>
#include <nuski/gfx/painter.h>
#include <nuski/gfx/text_layout.h>
#include <nuski/ui/icons.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <utility>

namespace todobench {
namespace {

using nuski::Color;
using nuski::WeakRef;
using nuski::gfx::AtlasRegion;
using nuski::gfx::Image;
using nuski::gfx::Painter;
using nuski::gfx::ParagraphLayout;
using nuski::gfx::RectF;
using nuski::gfx::SizeF;
using nuski::gfx::TextLayout;
using nuski::gfx::TextShapeParams;
using nuski::ui::UiContext;
using nuski::window::CursorShape;
using nuski::window::Key;
using nuski::window::KeyEvent;
using nuski::window::MouseButton;
using nuski::window::PointerButtonEvent;
using nuski::window::PointerMoveEvent;
using nuski::window::ScrollEvent;

constexpr float kIndentWidth = 18.f;
constexpr float kDisclosureSize = 18.f;
constexpr float kCompletionSize = 22.f;
constexpr float kMenuWidth = 26.f;
constexpr float kProjectIconSize = 16.f;
constexpr float kIconGap = 6.f;
constexpr float kMinListRowHeight = 34.f;
constexpr float kTitleFontSize = 14.f;
constexpr float kMetaFontSize = 12.f;
constexpr float kTableFontSize = 13.f;
constexpr float kTitleLineHeight = 19.f;
constexpr float kMetaHeight = 19.f;
constexpr float kScrollbarThickness = 6.f;
constexpr float kResizeHandleHalfWidth = 6.f;
constexpr float kDragThresholdSq = 100.f;
constexpr std::size_t kMaxIconCacheEntries = 128;
constexpr std::size_t kMaxIconFileBytes = 2u * 1024u * 1024u;

constexpr std::array<const char*, TaskTreeView::kColumnCount> kColumnTitles{
    "Task", "Status", "Priority", "Due", "Tags", "Project"};
constexpr std::array<float, TaskTreeView::kColumnCount> kMinColumnWidths{
    60.f, 72.f, 68.f, 84.f, 80.f, 80.f};

std::string_view trim_ascii(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

std::string to_lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool equals_ignore_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i]))
            != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

int hex_nibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

int parse_hex_byte(std::string_view text, std::size_t pos) noexcept {
    const int hi = hex_nibble(text[pos]);
    const int lo = hex_nibble(text[pos + 1]);
    if (hi < 0 || lo < 0) return -1;
    return (hi << 4) | lo;
}

std::optional<Color> parse_short_hex_color(std::string_view hex) noexcept {
    const int r = hex_nibble(hex[0]);
    const int g = hex_nibble(hex[1]);
    const int b = hex_nibble(hex[2]);
    if (r < 0 || g < 0 || b < 0) return std::nullopt;
    return Color{static_cast<std::uint8_t>(r * 17), static_cast<std::uint8_t>(g * 17),
                 static_cast<std::uint8_t>(b * 17), 255};
}

std::optional<Color> parse_hex_color(std::string_view hex) noexcept {
    if (hex.size() == 3) return parse_short_hex_color(hex);
    if (hex.size() == 6) {
        const int r = parse_hex_byte(hex, 0);
        const int g = parse_hex_byte(hex, 2);
        const int b = parse_hex_byte(hex, 4);
        if (r < 0 || g < 0 || b < 0) return std::nullopt;
        return Color{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                     static_cast<std::uint8_t>(b), 255};
    }
    if (hex.size() == 8) {
        const int a = parse_hex_byte(hex, 0);
        const int r = parse_hex_byte(hex, 2);
        const int g = parse_hex_byte(hex, 4);
        const int b = parse_hex_byte(hex, 6);
        if (a < 0 || r < 0 || g < 0 || b < 0) return std::nullopt;
        return Color{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                     static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(a)};
    }
    return std::nullopt;
}

std::optional<Color> parse_named_color(std::string_view lower) noexcept {
    struct NamedColor {
        std::string_view name;
        std::string_view hex;
    };
    static constexpr NamedColor kNamedColors[]{
        {"aliceblue", "f0f8ff"}, {"antiquewhite", "faebd7"}, {"aqua", "00ffff"},
        {"aquamarine", "7fffd4"}, {"azure", "f0ffff"}, {"beige", "f5f5dc"},
        {"bisque", "ffe4c4"}, {"black", "000000"}, {"blanchedalmond", "ffebcd"},
        {"blue", "0000ff"}, {"blueviolet", "8a2be2"}, {"brown", "a52a2a"},
        {"burlywood", "deb887"}, {"cadetblue", "5f9ea0"}, {"chartreuse", "7fff00"},
        {"chocolate", "d2691e"}, {"coral", "ff7f50"}, {"cornflowerblue", "6495ed"},
        {"cornsilk", "fff8dc"}, {"crimson", "dc143c"}, {"cyan", "00ffff"},
        {"darkblue", "00008b"}, {"darkcyan", "008b8b"}, {"darkgoldenrod", "b8860b"},
        {"darkgray", "a9a9a9"}, {"darkgreen", "006400"}, {"darkgrey", "a9a9a9"},
        {"darkkhaki", "bdb76b"}, {"darkmagenta", "8b008b"}, {"darkolivegreen", "556b2f"},
        {"darkorange", "ff8c00"}, {"darkorchid", "9932cc"}, {"darkred", "8b0000"},
        {"darksalmon", "e9967a"}, {"darkseagreen", "8fbc8f"}, {"darkslateblue", "483d8b"},
        {"darkslategray", "2f4f4f"}, {"darkslategrey", "2f4f4f"}, {"darkturquoise", "00ced1"},
        {"darkviolet", "9400d3"}, {"deeppink", "ff1493"}, {"deepskyblue", "00bfff"},
        {"dimgray", "696969"}, {"dimgrey", "696969"}, {"dodgerblue", "1e90ff"},
        {"firebrick", "b22222"}, {"floralwhite", "fffaf0"}, {"forestgreen", "228b22"},
        {"fuchsia", "ff00ff"}, {"gainsboro", "dcdcdc"}, {"ghostwhite", "f8f8ff"},
        {"gold", "ffd700"}, {"goldenrod", "daa520"}, {"gray", "808080"},
        {"green", "008000"}, {"greenyellow", "adff2f"}, {"grey", "808080"},
        {"honeydew", "f0fff0"}, {"hotpink", "ff69b4"}, {"indianred", "cd5c5c"},
        {"indigo", "4b0082"}, {"ivory", "fffff0"}, {"khaki", "f0e68c"},
        {"lavender", "e6e6fa"}, {"lavenderblush", "fff0f5"}, {"lawngreen", "7cfc00"},
        {"lemonchiffon", "fffacd"}, {"lightblue", "add8e6"}, {"lightcoral", "f08080"},
        {"lightcyan", "e0ffff"}, {"lightgoldenrodyellow", "fafad2"}, {"lightgray", "d3d3d3"},
        {"lightgreen", "90ee90"}, {"lightgrey", "d3d3d3"}, {"lightpink", "ffb6c1"},
        {"lightsalmon", "ffa07a"}, {"lightseagreen", "20b2aa"}, {"lightskyblue", "87cefa"},
        {"lightslategray", "778899"}, {"lightslategrey", "778899"}, {"lightsteelblue", "b0c4de"},
        {"lightyellow", "ffffe0"}, {"lime", "00ff00"}, {"limegreen", "32cd32"},
        {"linen", "faf0e6"}, {"magenta", "ff00ff"}, {"maroon", "800000"},
        {"mediumaquamarine", "66cdaa"}, {"mediumblue", "0000cd"}, {"mediumorchid", "ba55d3"},
        {"mediumpurple", "9370db"}, {"mediumseagreen", "3cb371"}, {"mediumslateblue", "7b68ee"},
        {"mediumspringgreen", "00fa9a"}, {"mediumturquoise", "48d1cc"}, {"mediumvioletred", "c71585"},
        {"midnightblue", "191970"}, {"mintcream", "f5fffa"}, {"mistyrose", "ffe4e1"},
        {"moccasin", "ffe4b5"}, {"navajowhite", "ffdead"}, {"navy", "000080"},
        {"oldlace", "fdf5e6"}, {"olive", "808000"}, {"olivedrab", "6b8e23"},
        {"orange", "ffa500"}, {"orangered", "ff4500"}, {"orchid", "da70d6"},
        {"palegoldenrod", "eee8aa"}, {"palegreen", "98fb98"}, {"paleturquoise", "afeeee"},
        {"palevioletred", "db7093"}, {"papayawhip", "ffefd5"}, {"peachpuff", "ffdab9"},
        {"peru", "cd853f"}, {"pink", "ffc0cb"}, {"plum", "dda0dd"},
        {"powderblue", "b0e0e6"}, {"purple", "800080"}, {"rebeccapurple", "663399"},
        {"red", "ff0000"}, {"rosybrown", "bc8f8f"}, {"royalblue", "4169e1"},
        {"saddlebrown", "8b4513"}, {"salmon", "fa8072"}, {"sandybrown", "f4a460"},
        {"seagreen", "2e8b57"}, {"seashell", "fff5ee"}, {"sienna", "a0522d"},
        {"silver", "c0c0c0"}, {"skyblue", "87ceeb"}, {"slateblue", "6a5acd"},
        {"slategray", "708090"}, {"slategrey", "708090"}, {"snow", "fffafa"},
        {"springgreen", "00ff7f"}, {"steelblue", "4682b4"}, {"tan", "d2b48c"},
        {"teal", "008080"}, {"thistle", "d8bfd8"}, {"tomato", "ff6347"},
        {"transparent", "00000000"}, {"turquoise", "40e0d0"}, {"violet", "ee82ee"},
        {"wheat", "f5deb3"}, {"white", "ffffff"}, {"whitesmoke", "f5f5f5"},
        {"yellow", "ffff00"}, {"yellowgreen", "9acd32"},
    };
    static_assert(std::ranges::is_sorted(kNamedColors, {}, &NamedColor::name));
    const auto it = std::ranges::lower_bound(kNamedColors, lower, {}, &NamedColor::name);
    if (it != std::end(kNamedColors) && it->name == lower) return parse_hex_color(it->hex);
    return std::nullopt;
}

std::optional<Color> parse_color(std::string_view text) {
    const auto trimmed = trim_ascii(text);
    if (trimmed.empty()) return std::nullopt;
    if (trimmed.front() == '#') return parse_hex_color(trimmed.substr(1));
    return parse_named_color(to_lower_ascii(trimmed));
}

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) out.append(sep);
        out.append(items[i]);
    }
    return out;
}

std::string project_display_name(const WorkspaceSnapshot& snapshot, const std::string& project_id) {
    const auto found = snapshot.projects.find(project_id);
    return found == snapshot.projects.end() ? project_id : found->second.display_name;
}

bool is_project_context(const std::string& context, const TaskRecord& task,
                        const WorkspaceSnapshot& snapshot) {
    if (context.empty()) return false;
    if (context == task.project_id) return true;
    return context == project_display_name(snapshot, task.project_id);
}

TaskProgress compute_task_progress(const TaskRecord& task, const WorkspaceSnapshot& snapshot,
                                   const TaskProgressMap* progress) {
    if (progress != nullptr) {
        const auto found = progress->find(task.id);
        return found == progress->end() ? TaskProgress{} : found->second;
    }
    TaskProgress counts;
    for (const auto& [id, candidate] : snapshot.tasks) {
        (void)id;
        if (candidate.parent_id != task.id) continue;
        ++counts.total;
        if (candidate.status == TaskStatus::Done) ++counts.completed;
    }
    return counts;
}

std::string format_due_iso(const std::string& due_yaml) {
    const auto due = CivilDate::parse_iso_date(trim_ascii(due_yaml));
    return due.valid() ? due.format_iso_date() : std::string{};
}

std::string format_hash_tags(const std::vector<std::string>& tags) {
    std::string out;
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (i != 0) out.push_back(' ');
        out.push_back('#');
        out.append(tags[i]);
    }
    return out;
}

std::string build_metadata_line(const TaskRecord& task, const WorkspaceSnapshot& snapshot,
                                const std::string& project_context, const TaskProgress& progress,
                                const std::string& due_iso, const std::string& project_name) {
    std::vector<std::string> parts;
    if (progress.total > 0) {
        parts.push_back("Subtasks: " + std::to_string(progress.completed) + "/"
                        + std::to_string(progress.total));
    }
    if (task.status != TaskStatus::Todo && task.status != TaskStatus::Done) {
        parts.push_back("Status: " + status_label(task.status));
    }
    if (task.priority != Priority::None && task.priority != Priority::Normal) {
        parts.push_back("Priority: " + priority_label(task.priority));
    }
    if (!due_iso.empty()) parts.push_back("Due " + due_iso);
    if (!task.tags.empty()) parts.push_back(format_hash_tags(task.tags));
    if (!is_project_context(project_context, task, snapshot) && !project_name.empty()) {
        parts.push_back("Project: " + project_name);
    }
    return join_strings(parts, "  \xc2\xb7  ");
}

void apply_row_formatting(TaskRowModel& row, const TaskRecord& task, const Settings& settings) {
    const auto appearance = evaluate_formatting_rules(
        task, settings.formatting_rules, CivilDate::current_local_date());
    if (appearance.foreground) row.foreground = parse_color(*appearance.foreground);
    if (appearance.background) row.background = parse_color(*appearance.background);
    if (appearance.bold) row.bold = *appearance.bold;
    if (appearance.italic) row.italic = *appearance.italic;
    if (appearance.strikethrough) row.strikethrough = *appearance.strikethrough;
    const auto icon = settings.project_icons.find(task.project_id);
    if (icon != settings.project_icons.end() && !icon->second.empty()) {
        row.project_icon_path = icon->second;
    }
}

void apply_tag_colors(TaskRowModel& row, const TaskRecord& task, const Settings& settings) {
    for (const auto& tag : task.tags) {
        const auto found = settings.tag_colors.find(tag);
        if (found == settings.tag_colors.end()) continue;
        const auto bg = parse_color(found->second);
        if (!bg) continue;
        row.tag_background = *bg;
        row.tag_foreground = nuski::readableText(*bg, {255, 255, 255, 255}, {0, 0, 0, 255});
        return;
    }
}

bool has_non_null_children(
    const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children,
    const std::string& id) {
    const auto found = children.find(id);
    if (found == children.end()) return false;
    return std::any_of(found->second.begin(), found->second.end(),
                       [](const TaskRecord* ptr) { return ptr != nullptr; });
}

struct FlattenContext {
    const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children;
    const Settings& settings;
    const WorkspaceSnapshot& snapshot;
    const std::string& project_context;
    const TaskProgressMap& progress;
    const std::unordered_set<std::string>& collapsed_ids;
    std::unordered_set<std::string>& active_ancestors;
    std::vector<TaskRowModel>& out;
};

void flatten_branch(const std::vector<const TaskRecord*>& nodes, int depth, FlattenContext& ctx) {
    for (const auto* task : nodes) {
        if (task == nullptr) continue;
        if (!ctx.active_ancestors.insert(task->id).second) continue;
        const bool has_kids = has_non_null_children(ctx.children, task->id);
        const bool expanded = !has_kids || (ctx.collapsed_ids.find(task->id) == ctx.collapsed_ids.end());
        ctx.out.push_back(make_task_row(*task, ctx.settings, ctx.snapshot, ctx.project_context,
                                        &ctx.progress, depth, has_kids, expanded));
        if (has_kids && expanded) {
            const auto found = ctx.children.find(task->id);
            if (found != ctx.children.end()) flatten_branch(found->second, depth + 1, ctx);
        }
        ctx.active_ancestors.erase(task->id);
    }
}

float estimate_char_advance(unsigned char ch, float font_size) noexcept {
    if (ch >= 0x80u) return font_size * 0.92f;
    if (ch == ' ') return font_size * 0.28f;
    constexpr std::string_view kNarrow = "ilI1|.,:;!'";
    constexpr std::string_view kWide = "mwMW";
    const char c = static_cast<char>(ch);
    if (kNarrow.find(c) != std::string_view::npos) return font_size * 0.34f;
    if (kWide.find(c) != std::string_view::npos) return font_size * 0.78f;
    return font_size * 0.54f;
}

int estimate_wrapped_lines(std::string_view text, float font_size, float max_width, bool bold) noexcept {
    if (text.empty()) return 1;
    const float limit = std::max(40.f, max_width);
    const float scale = bold ? 1.06f : 1.0f;
    int lines = 1;
    float line_w = 0.f;
    float word_w = 0.f;
    for (const char raw : text) {
        if (raw == '\n') {
            ++lines;
            line_w = 0.f;
            word_w = 0.f;
            continue;
        }
        const float adv = estimate_char_advance(static_cast<unsigned char>(raw), font_size) * scale;
        if (raw == ' ') {
            line_w += word_w + adv;
            word_w = 0.f;
            if (line_w > limit) {
                ++lines;
                line_w = 0.f;
            }
            continue;
        }
        word_w += adv;
        if (line_w + word_w > limit) {
            ++lines;
            line_w = 0.f;
            if (word_w > limit) word_w = adv;
        }
    }
    return std::max(1, lines);
}

float title_fixed_width(const TaskRowModel& row) noexcept {
    const float icon = row.project_icon_path.empty() ? 0.f : kProjectIconSize + kIconGap;
    return 4.f + kDisclosureSize + 2.f + kCompletionSize + 7.f + icon + kMenuWidth + 10.f;
}

float row_indent(const TaskRowModel& row, float width) noexcept {
    const float room = std::max(0.f, width - title_fixed_width(row) - 40.f);
    const float levels = std::min(static_cast<float>(std::max(0, row.depth)), std::floor(room / kIndentWidth));
    return levels * kIndentWidth;
}

float title_available_width_for_row(const TaskRowModel& row, float layout_width) noexcept {
    return std::max(40.f, layout_width - title_fixed_width(row) - row_indent(row, layout_width));
}

float estimate_list_row_height(const TaskRowModel& row, float layout_width) noexcept {
    const float avail_w = title_available_width_for_row(row, layout_width);
    const int lines = estimate_wrapped_lines(row.title, kTitleFontSize, avail_w, row.bold);
    const float title_h = static_cast<float>(lines) * kTitleLineHeight;
    const float meta_h = row.metadata_line.empty() ? 0.f : kMetaHeight;
    return std::max(kMinListRowHeight, title_h + meta_h + 14.f);
}

float safe_scale(const UiContext& c) noexcept {
    return (std::isfinite(c.scale) && c.scale > 0.f) ? c.scale : 1.f;
}

TextShapeParams make_shape_params(const UiContext& c) noexcept {
    TextShapeParams params;
    params.direction = (c.baseDirection == nuski::ui::LayoutDirection::Rtl)
        ? nuski::gfx::BidiDirection::Rtl
        : nuski::gfx::BidiDirection::Auto;
    return params;
}

ParagraphLayout layout_wrapped_title(const UiContext& c, const TaskRowModel& row, float max_width) {
    const float scale = safe_scale(c);
    const float clamped_w = std::max(20.f, max_width);
    if (!row.bold && !row.italic) return c.wrapText(row.title, kTitleFontSize, clamped_w);
    const std::uint16_t weight = row.bold ? 700u : 400u;
    return TextLayout::wrap(row.title, c.glyphs.fonts, kTitleFontSize,
                            static_cast<double>(clamped_w) * scale,
                            make_shape_params(c), scale, weight, row.italic);
}

void paint_strikethrough_line(Painter& p, UiContext& c, float x_phys, float y_phys,
                              float width_phys, float max_w_phys, Color fg) {
    const float scale = safe_scale(c);
    const float w = std::min(width_phys, max_w_phys);
    if (w <= 0.f) return;
    c.fill(p, {x_phys / scale, y_phys / scale, w / scale, 1.f}, fg);
}

float paint_wrapped_title(Painter& p, UiContext& c, RectF box, const TaskRowModel& row, Color fg) {
    const RectF phys = c.physical(box);
    if (phys.empty()) return box.y;
    const float scale = safe_scale(c);
    const auto layout = layout_wrapped_title(c, row, box.width);
    const bool clip = layout.width > static_cast<double>(phys.width) + 0.5
        || layout.height > static_cast<double>(phys.height) + 0.5;
    if (clip) p.pushClip(phys);
    double y = phys.y;
    for (const auto& line : layout.lines) {
        if (y >= static_cast<double>(phys.bottom())) break;
        const float baseline = static_cast<float>(y + line.ascent);
        c.glyphs.draw(p, line.run, phys.x, baseline, kTitleFontSize * scale, fg);
        if (row.strikethrough) {
            const float strike_y = static_cast<float>(y + line.ascent * 0.65);
            paint_strikethrough_line(p, c, phys.x, strike_y,
                                     static_cast<float>(line.run.width()), phys.width, fg);
        }
        y += line.ascent + line.descent + std::max(0.0, line.lineGap);
    }
    if (clip) p.popClip();
    const float logical_end = static_cast<float>(y / scale);
    return std::max(box.y + kTitleLineHeight, logical_end);
}

void paint_styled_single_line(Painter& p, UiContext& c, RectF box, std::string_view text,
                              float font_size, Color fg, bool bold, bool italic, bool strike) {
    if (!bold && !italic && !strike) {
        c.text(p, box, text, fg, font_size, false, true);
        return;
    }
    const RectF phys = c.physical(box);
    if (phys.empty() || text.empty()) return;
    const float scale = safe_scale(c);
    const auto params = make_shape_params(c);
    const std::uint16_t weight = bold ? 700u : 400u;
    const auto elided = TextLayout::ellipsize(text, c.glyphs.fonts, font_size,
                                              static_cast<double>(phys.width),
                                              params, scale, weight, italic);
    const auto run = TextLayout::shape(elided, c.glyphs.fonts, font_size, params,
                                       scale, weight, italic);
    const auto metrics = c.glyphs.fonts.primary().metrics();
    const float px = font_size * scale;
    const float upem = metrics.units_per_em > 0 ? static_cast<float>(metrics.units_per_em) : 1000.f;
    const float ascent = static_cast<float>(metrics.ascent) * px / upem;
    const float descent = static_cast<float>(-metrics.descent) * px / upem;
    const float baseline = phys.y + (phys.height + ascent - descent) * 0.5f;
    p.pushClip(phys);
    c.glyphs.draw(p, run, phys.x, baseline, px, fg);
    if (strike) {
        paint_strikethrough_line(p, c, phys.x, baseline - ascent * 0.35f,
                                 static_cast<float>(run.width()), phys.width, fg);
    }
    p.popClip();
}

void paint_overflow_dots(Painter& p, UiContext& c, RectF rect, Color color) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    constexpr float kDot = 3.f;
    constexpr float kStep = 5.f;
    for (int i = -1; i <= 1; ++i) {
        const float dx = static_cast<float>(i) * kStep;
        c.fill(p, {cx + dx - kDot * 0.5f, cy - kDot * 0.5f, kDot, kDot}, color, kDot * 0.5f);
    }
}

void paint_completion_box(Painter& p, UiContext& c, RectF rect, TaskStatus status, bool done,
                          bool hot, nuski::ui::IconMask& check_mask) {
    const Color control = status_color(done ? TaskStatus::Done : status);
    const RectF box{rect.x + 3.f, rect.y + 3.f, rect.width - 6.f, rect.height - 6.f};
    Color bg = c.theme.surface;
    if (hot) {
        Color tint = control;
        tint.a = 38;
        bg = nuski::blend(tint, bg);
    }
    c.fill(p, box, bg, 3.f);
    c.outline(p, box, control, 3.f, 1.5f);
    if (done) {
        check_mask.draw(p, c, nuski::ui::inset(box, 2.f, 2.f), control);
    }
}

void paint_tag_cell(Painter& p, UiContext& c, RectF cell, const TaskRowModel& row, Color fg) {
    if (row.tags_text.empty()) return;
    if (!row.tag_background) {
        c.text(p, nuski::ui::inset(cell, 8.f, 0.f), row.tags_text, fg, kTableFontSize, false, true);
        return;
    }
    const RectF chip = nuski::ui::inset(cell, 6.f, 4.f);
    c.fill(p, chip, *row.tag_background, 4.f);
    const Color chip_fg = row.tag_foreground.value_or(
        nuski::readableText(*row.tag_background, {255, 255, 255, 255}, {0, 0, 0, 255}));
    c.text(p, nuski::ui::inset(chip, 6.f, 0.f), row.tags_text, chip_fg, kMetaFontSize, false, true);
}

bool axis_has_room(float delta, float offset, float max_offset) noexcept {
    if (delta > 0.f) return offset < max_offset;
    if (delta < 0.f) return offset > 0.f;
    return false;
}

std::optional<std::vector<std::uint8_t>> read_small_file(const std::string& path) {
    std::error_code ec;
    const auto fs_path = std::filesystem::path(path);
    if (!std::filesystem::is_regular_file(fs_path, ec)) return std::nullopt;
    const auto sz = std::filesystem::file_size(fs_path, ec);
    if (ec || sz == 0 || sz > kMaxIconFileBytes) return std::nullopt;
    std::ifstream in(fs_path, std::ios::binary);
    if (!in) return std::nullopt;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(sz));
    if (!in) return std::nullopt;
    return bytes;
}

std::optional<Image> decode_project_icon(const std::string& path, unsigned px) {
    const auto bytes = read_small_file(path);
    if (!bytes) return std::nullopt;
    const auto ext = to_lower_ascii(std::filesystem::path(path).extension().string());
    if (ext == ".svg") {
        const std::string_view svg(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        return nuski::gfx::rasterizeSvg(svg, px, px);
    }
    if (ext == ".png") return nuski::gfx::decodePng(*bytes);
    if (ext == ".jpg" || ext == ".jpeg") return nuski::gfx::decodeJpeg(*bytes);
    return std::nullopt;
}

std::size_t step_up(std::size_t cur, std::size_t count, std::size_t delta) noexcept {
    if (cur >= count) return count - 1;
    return cur > delta ? cur - delta : 0;
}

std::size_t step_down(std::size_t cur, std::size_t count, std::size_t delta) noexcept {
    if (cur >= count) return 0;
    return std::min(count - 1, cur + delta);
}

std::optional<std::size_t> vertical_target_index(Key key, std::size_t cur, std::size_t count,
                                                 std::size_t page_rows) noexcept {
    if (count == 0) return std::nullopt;
    if (key == Key::Home) return 0;
    if (key == Key::End) return count - 1;
    if (key == Key::Up) return step_up(cur, count, 1);
    if (key == Key::Down) return step_down(cur, count, 1);
    if (key == Key::PageUp) return step_up(cur, count, page_rows);
    if (key == Key::PageDown) return step_down(cur, count, page_rows);
    return std::nullopt;
}

Color resolve_row_bg(const nuski::ThemeTokens& t, const TaskRowModel& row,
                     bool selected, bool hot, bool table, std::size_t idx) noexcept {
    if (selected) return t.selection;
    if (hot) return t.surfaceHover;
    if (row.background) return *row.background;
    if (table && (idx & 1u) != 0u) return t.surfaceSunken;
    return t.surface;
}

Color resolve_row_fg(const nuski::ThemeTokens& t, const TaskRowModel& row,
                     bool selected) noexcept {
    if (selected) return nuski::ensureContrast(t.onSelection, t.selection);
    return row.foreground.value_or(t.text);
}

}  // namespace

TaskProgressMap count_task_progress(const WorkspaceSnapshot& snapshot) {
    TaskProgressMap progress;
    for (const auto& [id, task] : snapshot.tasks) {
        (void)id;
        if (task.parent_id.empty()) continue;
        auto& counts = progress[task.parent_id];
        ++counts.total;
        if (task.status == TaskStatus::Done) ++counts.completed;
    }
    return progress;
}

std::string status_label(TaskStatus status) {
    switch (status) {
    case TaskStatus::Todo: return "To do";
    case TaskStatus::InProgress: return "In progress";
    case TaskStatus::Waiting: return "Waiting";
    case TaskStatus::Done: return "Done";
    case TaskStatus::Cancelled: return "Cancelled";
    }
    return "To do";
}

std::string priority_label(Priority priority) {
    switch (priority) {
    case Priority::None: return "None";
    case Priority::Low: return "Low";
    case Priority::Normal: return "Normal";
    case Priority::High: return "High";
    case Priority::Urgent: return "Urgent";
    }
    return "Normal";
}

Color status_color(TaskStatus status) {
    switch (status) {
    case TaskStatus::Todo: return {0x78, 0x90, 0x9c, 0xff};
    case TaskStatus::InProgress: return {0x19, 0x76, 0xd2, 0xff};
    case TaskStatus::Waiting: return {0xed, 0x6c, 0x02, 0xff};
    case TaskStatus::Done: return {0x2e, 0x7d, 0x32, 0xff};
    case TaskStatus::Cancelled: return {0x75, 0x75, 0x75, 0xff};
    }
    return {0x78, 0x90, 0x9c, 0xff};
}

TaskRowModel make_task_row(const TaskRecord& task, const Settings& settings,
                           const WorkspaceSnapshot& snapshot, const std::string& project_context,
                           const TaskProgressMap* progress, int depth, bool has_children,
                           bool expanded) {
    TaskRowModel row;
    row.task_id = task.id;
    row.parent_id = task.parent_id;
    row.title = task.title;
    row.status = task.status;
    row.priority = task.priority;
    row.completed = task.status == TaskStatus::Done;
    row.due_iso = format_due_iso(task.due_yaml);
    row.tags = task.tags;
    row.tags_text = join_strings(task.tags, ", ");
    row.project_id = task.project_id;
    row.project_name = project_display_name(snapshot, task.project_id);
    row.progress = compute_task_progress(task, snapshot, progress);
    row.depth = depth;
    row.has_children = has_children;
    row.expanded = expanded;
    row.metadata_line = build_metadata_line(task, snapshot, project_context,
                                            row.progress, row.due_iso, row.project_name);
    row.tooltip = task.title;
    if (!row.metadata_line.empty()) row.tooltip += "\n" + row.metadata_line;
    row.tooltip += row.completed ? "\nReopen task" : "\nComplete task";
    row.accessible_name = status_label(task.status) + ". " + task.title;
    row.accessible_description = row.completed
        ? "Space: Reopen task. Enter: show details. Shift+F10: task menu."
        : "Space: Complete task. Enter: show details. Shift+F10: task menu.";
    apply_row_formatting(row, task, settings);
    apply_tag_colors(row, task, settings);
    return row;
}

std::vector<TaskRowModel> flatten_task_tree(
    const std::vector<const TaskRecord*>& roots,
    const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children,
    const Settings& settings, const WorkspaceSnapshot& snapshot,
    const std::string& project_context, const TaskProgressMap& progress,
    const std::unordered_set<std::string>& collapsed_ids) {
    std::vector<TaskRowModel> out;
    out.reserve(roots.size());
    std::unordered_set<std::string> active;
    FlattenContext ctx{children, settings, snapshot, project_context, progress,
                       collapsed_ids, active, out};
    flatten_branch(roots, 0, ctx);
    return out;
}

// --- TaskTreeView ---

TaskTreeView::TaskTreeView() : Widget(nuski::ui::SemanticRole::Tree) {
    states.focusable = true;
    focusVisual = nuski::ui::FocusVisual::Custom;
    allowElide = true;
    chevron_right_mask_.setProvider(
        "todobench/tree/chevron_right",
        [](unsigned px) { return nuski::ui::icons::render(nuski::ui::icons::chevronRight, px); });
    chevron_down_mask_.setProvider(
        "todobench/tree/chevron_down",
        [](unsigned px) { return nuski::ui::icons::render(nuski::ui::icons::chevronDown, px); });
    check_mask_.setProvider(
        "todobench/tree/check",
        [](unsigned px) { return nuski::ui::icons::render(nuski::ui::icons::check, px); });
    rebuild_column_offsets();
}

void TaskTreeView::set_tree(
    const std::vector<const TaskRecord*>& roots,
    const std::unordered_map<std::string, std::vector<const TaskRecord*>>& children,
    const Settings& settings, const WorkspaceSnapshot& snapshot,
    const std::string& project_context, const TaskProgressMap* progress) {
    const TaskProgressMap computed = progress == nullptr ? count_task_progress(snapshot)
                                                         : TaskProgressMap{};
    const TaskProgressMap& active_progress = progress != nullptr ? *progress : computed;
    const std::unordered_set<std::string> no_collapsed;
    all_rows_ = flatten_task_tree(roots, children, settings, snapshot, project_context,
                                  active_progress, no_collapsed);
    clear_drag_state();
    rebuild_parent_map();
    // The displayed tree may omit intermediate ancestors of a drop target.
    parent_by_id_.reserve(std::max(parent_by_id_.size(), snapshot.tasks.size()));
    for (const auto& [id, task] : snapshot.tasks) {
        if (!task.parent_id.empty()) parent_by_id_[id] = task.parent_id;
    }
    rebuild_visible_rows();
    const bool sel_changed = prune_selection_to_visible();
    rebuild_row_offsets();
    clamp_scroll();
    sync_widget_metadata();
    if (sel_changed) notify_selection_changed();
}

void TaskTreeView::set_rows(std::vector<TaskRowModel> rows) {
    all_rows_ = std::move(rows);
    collapsed_ids_.clear();
    for (const auto& row : all_rows_) {
        if (row.has_children && !row.expanded) collapsed_ids_.insert(row.task_id);
    }
    clear_drag_state();
    rebuild_parent_map();
    rebuild_visible_rows();
    const bool sel_changed = prune_selection_to_visible();
    rebuild_row_offsets();
    clamp_scroll();
    sync_widget_metadata();
    if (sel_changed) notify_selection_changed();
}

const std::vector<TaskRowModel>& TaskTreeView::visible_rows() const noexcept {
    return visible_rows_;
}

void TaskTreeView::set_layout(std::string_view requested, const std::vector<int>& hidden_columns) {
    layout_ = equals_ignore_case(requested, "table") ? "table" : "list";
    if (is_table()) {
        hidden_columns_ = hidden_columns;
        column_widths_[kTitleColumn] = std::max(kMinTitleColumnWidth, column_widths_[kTitleColumn]);
    }
    clear_drag_state();
    hover_resize_col_ = -1;
    rebuild_column_offsets();
    rebuild_row_offsets();
    clamp_scroll();
}

std::string TaskTreeView::layout() const {
    return layout_;
}

const std::vector<int>& TaskTreeView::hidden_columns() const noexcept {
    return hidden_columns_;
}

void TaskTreeView::set_completion_key_enabled(bool enabled) {
    completion_key_enabled_ = enabled;
}

void TaskTreeView::set_drag_enabled(bool enabled) {
    drag_enabled_ = enabled;
    if (!enabled) clear_drag_state();
}

bool TaskTreeView::set_expanded(std::string_view task_id, bool expanded) {
    const auto it = std::find_if(all_rows_.begin(), all_rows_.end(),
                                 [&](const TaskRowModel& r) { return r.task_id == task_id; });
    if (it == all_rows_.end() || !it->has_children) return false;
    const bool currently_expanded = collapsed_ids_.find(it->task_id) == collapsed_ids_.end();
    if (currently_expanded == expanded) return false;
    const std::string id = it->task_id;
    if (expanded) collapsed_ids_.erase(id);
    else collapsed_ids_.insert(id);
    rebuild_visible_rows();
    const bool sel_changed = prune_selection_to_visible();
    rebuild_row_offsets();
    clamp_scroll();
    sync_widget_metadata();
    WeakRef<TaskTreeView> self(*this);
    clear_drag_state();
    expansionChanged.emit(id, expanded);
    if (self.alive() && sel_changed) notify_selection_changed();
    return true;
}

bool TaskTreeView::is_expanded(std::string_view task_id) const {
    return collapsed_ids_.find(std::string(task_id)) == collapsed_ids_.end();
}

void TaskTreeView::expand_all() {
    std::vector<std::string> changed;
    for (const auto& row : all_rows_) {
        if (row.has_children && collapsed_ids_.erase(row.task_id) > 0) {
            changed.push_back(row.task_id);
        }
    }
    if (changed.empty()) return;
    rebuild_visible_rows();
    rebuild_row_offsets();
    clamp_scroll();
    WeakRef<TaskTreeView> self(*this);
    for (const auto& id : changed) {
        if (!self.alive()) return;
        clear_drag_state();
        expansionChanged.emit(id, true);
    }
}

void TaskTreeView::collapse_all() {
    std::vector<std::string> changed;
    for (const auto& row : all_rows_) {
        if (row.has_children && collapsed_ids_.insert(row.task_id).second) {
            changed.push_back(row.task_id);
        }
    }
    if (changed.empty()) return;
    rebuild_visible_rows();
    const bool sel_changed = prune_selection_to_visible();
    rebuild_row_offsets();
    clamp_scroll();
    sync_widget_metadata();
    WeakRef<TaskTreeView> self(*this);
    for (const auto& id : changed) {
        if (!self.alive()) return;
        clear_drag_state();
        expansionChanged.emit(id, false);
    }
    if (self.alive() && sel_changed) notify_selection_changed();
}

std::string TaskTreeView::current_task_id() const {
    return current_task_id_;
}

std::vector<std::string> TaskTreeView::selected_task_ids() const {
    std::vector<std::string> out;
    out.reserve(selected_ids_.size());
    for (const auto& row : visible_rows_) {
        if (selected_ids_.find(row.task_id) != selected_ids_.end()) {
            out.push_back(row.task_id);
        }
    }
    return out;
}

void TaskTreeView::set_current_task_id(std::string_view task_id) {
    if (task_id.empty()) {
        if (current_task_id_.empty()) return;
        current_task_id_.clear();
        sync_widget_metadata();
        notify_selection_changed();
        return;
    }
    const std::size_t idx = find_visible_index(task_id);
    if (idx == kNone) return;
    const std::string id = visible_rows_[idx].task_id;
    const bool already_selected = selected_ids_.find(id) != selected_ids_.end();
    const bool changed = current_task_id_ != id || !already_selected;
    current_task_id_ = id;
    anchor_task_id_ = id;
    if (!already_selected) {
        selected_ids_.clear();
        selected_ids_.insert(id);
    }
    reveal_row(idx);
    sync_widget_metadata();
    if (changed) notify_selection_changed();
}

void TaskTreeView::set_selected_task_ids(const std::vector<std::string>& ids) {
    std::unordered_set<std::string> next_sel;
    std::string first_visible;
    for (const auto& id : ids) {
        if (id_to_visible_index_.find(id) == id_to_visible_index_.end()) continue;
        if (first_visible.empty()) first_visible = id;
        next_sel.insert(id);
    }
    std::string next_cur = current_task_id_;
    if (next_cur.empty() || next_sel.find(next_cur) == next_sel.end()) {
        next_cur = first_visible;
    }
    if (next_sel == selected_ids_ && next_cur == current_task_id_) return;
    selected_ids_ = std::move(next_sel);
    current_task_id_ = std::move(next_cur);
    anchor_task_id_ = current_task_id_;
    sync_widget_metadata();
    notify_selection_changed();
}

void TaskTreeView::select_all() {
    if (visible_rows_.empty()) return;
    const bool had_all = selected_ids_.size() == visible_rows_.size();
    selected_ids_.clear();
    for (const auto& row : visible_rows_) selected_ids_.insert(row.task_id);
    if (current_task_id_.empty()) {
        current_task_id_ = visible_rows_.front().task_id;
        anchor_task_id_ = current_task_id_;
    }
    sync_widget_metadata();
    if (!had_all) notify_selection_changed();
}

void TaskTreeView::clear_selection() {
    if (selected_ids_.empty() && current_task_id_.empty()) return;
    selected_ids_.clear();
    current_task_id_.clear();
    anchor_task_id_.clear();
    sync_widget_metadata();
    notify_selection_changed();
}

float TaskTreeView::column_width(int column) const {
    if (column < 0 || column >= kColumnCount) return 0.f;
    return column_widths_[static_cast<std::size_t>(column)];
}

void TaskTreeView::set_column_width(int column, float width) {
    if (column < 0 || column >= kColumnCount || !std::isfinite(width)) return;
    const float min_w = (column == kTitleColumn && is_table())
        ? kMinTitleColumnWidth
        : kMinColumnWidths[static_cast<std::size_t>(column)];
    const float clamped = std::max(min_w, width);
    if (column_widths_[static_cast<std::size_t>(column)] == clamped) return;
    column_widths_[static_cast<std::size_t>(column)] = clamped;
    rebuild_column_offsets();
    clamp_scroll();
}

float TaskTreeView::scroll_x() const noexcept { return scroll_x_; }
float TaskTreeView::scroll_y() const noexcept { return scroll_y_; }

float TaskTreeView::max_scroll_x() const noexcept {
    if (!is_table()) return 0.f;
    return std::max(0.f, total_columns_width() - bounds.width);
}

float TaskTreeView::max_scroll_y() const noexcept {
    const float body_h = std::max(0.f, bounds.height - header_height());
    return std::max(0.f, total_content_height() - body_h);
}

void TaskTreeView::scroll_to(float x, float y) {
    if (std::isfinite(x)) scroll_x_ = std::clamp(x, 0.f, max_scroll_x());
    if (std::isfinite(y)) scroll_y_ = std::clamp(y, 0.f, max_scroll_y());
}

std::pair<std::size_t, std::size_t> TaskTreeView::visible_row_range() const noexcept {
    if (visible_rows_.empty()) return {0, 0};
    const RectF body = body_rect();
    if (body.empty()) return {0, 0};
    const RectF vis = clippedBounds.empty() ? body : body.intersected(clippedBounds);
    if (vis.empty()) return {0, 0};
    const float top = std::max(0.f, (vis.y - body.y) + scroll_y_);
    const float bottom = std::max(top, (vis.bottom() - body.y) + scroll_y_);
    const std::size_t first = row_index_at_offset(top);
    // The bottom edge is exclusive, including when it falls on a row boundary.
    const std::size_t last = std::min(visible_rows_.size(), row_index_at_offset(std::nextafter(bottom, top)) + 1);
    return first < last ? std::pair{first, last} : std::pair<std::size_t, std::size_t>{0, 0};
}

RectF TaskTreeView::row_bounds(std::size_t idx) const noexcept {
    if (idx >= visible_rows_.size()) return {};
    const float top = bounds.y + header_height() + row_top(idx) - scroll_y_;
    const float height = is_table() ? kTableRowHeight : row_heights_[idx];
    const float width = is_table() ? std::max(bounds.width, total_columns_width()) : bounds.width;
    return {bounds.x - (is_table() ? scroll_x_ : 0.f), top, width, height};
}

RectF TaskTreeView::title_cell_rect(std::size_t idx) const noexcept {
    const RectF rbox = row_bounds(idx);
    if (rbox.empty()) return {};
    if (!is_table()) return {bounds.x, rbox.y, bounds.width, rbox.height};
    return {bounds.x - scroll_x_, rbox.y, column_widths_[kTitleColumn], rbox.height};
}

RectF TaskTreeView::chevron_rect(std::size_t idx) const noexcept {
    if (idx >= visible_rows_.size()) return {};
    const RectF cell = title_cell_rect(idx);
    const float x = cell.x + 4.f + row_indent(visible_rows_[idx], cell.width);
    return {x, cell.y + (cell.height - kDisclosureSize) * 0.5f, kDisclosureSize, kDisclosureSize};
}

RectF TaskTreeView::completion_rect(std::size_t idx) const noexcept {
    if (idx >= visible_rows_.size()) return {};
    const RectF chev = chevron_rect(idx);
    const RectF cell = title_cell_rect(idx);
    return {chev.right() + 2.f, cell.y + (cell.height - kCompletionSize) * 0.5f,
            kCompletionSize, kCompletionSize};
}

RectF TaskTreeView::menu_rect(std::size_t idx) const noexcept {
    if (idx >= visible_rows_.size()) return {};
    const RectF cell = title_cell_rect(idx);
    const float h = std::max(18.f, std::min(26.f, cell.height - 6.f));
    const float min_x = cell.x + 4.f + kDisclosureSize + 2.f + kCompletionSize + 2.f;
    return {std::max(min_x, cell.right() - kMenuWidth - 4.f), cell.y + (cell.height - h) * 0.5f, kMenuWidth, h};
}

bool TaskTreeView::is_table() const noexcept { return layout_ == "table"; }
float TaskTreeView::header_height() const noexcept { return is_table() ? kTableHeaderHeight : 0.f; }

RectF TaskTreeView::body_rect() const noexcept {
    const float hdr = header_height();
    return {bounds.x, bounds.y + hdr, bounds.width, std::max(0.f, bounds.height - hdr)};
}

bool TaskTreeView::is_column_hidden(int col) const noexcept {
    if (col == kTitleColumn) return false;
    if (!is_table()) return true;
    return std::find(hidden_columns_.begin(), hidden_columns_.end(), col) != hidden_columns_.end();
}

float TaskTreeView::total_columns_width() const noexcept {
    return col_offsets_.empty() ? 0.f : col_offsets_.back();
}

float TaskTreeView::total_content_height() const noexcept {
    return row_top(visible_rows_.size());
}

float TaskTreeView::list_layout_width() const noexcept {
    return bounds.width > 40.f ? bounds.width : 420.f;
}

RectF TaskTreeView::header_cell_rect(std::size_t vis_idx) const noexcept {
    if (!is_table() || vis_idx >= visible_columns_.size()) return {};
    const int col = visible_columns_[vis_idx];
    return {bounds.x + col_offsets_[vis_idx] - scroll_x_, bounds.y,
            column_widths_[static_cast<std::size_t>(col)], kTableHeaderHeight};
}

RectF TaskTreeView::resize_handle_rect(std::size_t vis_idx) const noexcept {
    if (!is_table() || vis_idx >= visible_columns_.size()) return {};
    const float hdr_h = std::min(kTableHeaderHeight, bounds.height);
    if (hdr_h <= 0.f) return {};
    const float right = bounds.x + col_offsets_[vis_idx + 1] - scroll_x_;
    const RectF handle{right - kResizeHandleHalfWidth, bounds.y,
                       kResizeHandleHalfWidth * 2.f, hdr_h};
    return handle.intersected({bounds.x, bounds.y, bounds.width, hdr_h});
}

std::size_t TaskTreeView::row_at(float x, float y) const noexcept {
    if (visible_rows_.empty() || scrollbar_at(x, y) != ScrollAxis::None) return kNone;
    const RectF body = body_rect();
    const RectF hit_area = clippedBounds.empty() ? body : body.intersected(clippedBounds);
    if (!nuski::ui::contains(hit_area, x, y)) return kNone;
    const float rel_y = (y - body.y) + scroll_y_;
    if (rel_y < 0.f || rel_y >= total_content_height()) return kNone;
    const std::size_t idx = row_index_at_offset(rel_y);
    return idx < visible_rows_.size() ? idx : kNone;
}

int TaskTreeView::resize_handle_at(float x, float y) const noexcept {
    if (!is_table() || y < bounds.y || y >= bounds.y + kTableHeaderHeight) return -1;
    if (!clippedBounds.empty() && !nuski::ui::contains(clippedBounds, x, y)) return -1;
    for (std::size_t i = visible_columns_.size(); i > 0; --i) {
        if (nuski::ui::contains(resize_handle_rect(i - 1), x, y)) {
            return visible_columns_[i - 1];
        }
    }
    return -1;
}

std::size_t TaskTreeView::find_visible_index(std::string_view task_id) const noexcept {
    if (task_id.empty()) return kNone;
    const auto it = id_to_visible_index_.find(std::string(task_id));
    return it == id_to_visible_index_.end() ? kNone : it->second;
}

std::size_t TaskTreeView::find_visible_parent(std::size_t idx) const noexcept {
    if (idx >= visible_rows_.size()) return kNone;
    const int target_depth = visible_rows_[idx].depth;
    if (target_depth <= 0) return kNone;
    for (std::size_t i = idx; i > 0; --i) {
        if (visible_rows_[i - 1].depth < target_depth) return i - 1;
    }
    const auto found = parent_by_id_.find(visible_rows_[idx].task_id);
    if (found != parent_by_id_.end()) return find_visible_index(found->second);
    return kNone;
}

std::size_t TaskTreeView::page_row_count() const noexcept {
    const float body_h = std::max(kTableRowHeight, bounds.height - header_height());
    const float avg_h = visible_rows_.empty()
        ? kTableRowHeight
        : std::max(kTableRowHeight, total_content_height() / static_cast<float>(visible_rows_.size()));
    return std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(body_h / avg_h)));
}

void TaskTreeView::rebuild_column_offsets() {
    visible_columns_.clear();
    col_offsets_.clear();
    col_offsets_.push_back(0.f);
    float acc = 0.f;
    for (int col = 0; col < kColumnCount; ++col) {
        if (is_column_hidden(col)) continue;
        visible_columns_.push_back(col);
        acc += column_widths_[static_cast<std::size_t>(col)];
        col_offsets_.push_back(acc);
    }
}

void TaskTreeView::rebuild_parent_map() {
    parent_by_id_.clear();
    parent_by_id_.reserve(all_rows_.size());
    std::vector<std::pair<int, std::string>> stack;
    for (const auto& row : all_rows_) {
        while (!stack.empty() && stack.back().first >= row.depth) stack.pop_back();
        if (!row.parent_id.empty()) {
            parent_by_id_[row.task_id] = row.parent_id;
        } else if (!stack.empty()) {
            parent_by_id_[row.task_id] = stack.back().second;
        }
        stack.emplace_back(row.depth, row.task_id);
    }
}

void TaskTreeView::rebuild_visible_rows() {
    visible_rows_.clear();
    visible_rows_.reserve(all_rows_.size());
    id_to_visible_index_.clear();
    id_to_visible_index_.reserve(all_rows_.size());
    int hidden_depth = std::numeric_limits<int>::max();
    for (const auto& src : all_rows_) {
        if (src.depth > hidden_depth) continue;
        hidden_depth = std::numeric_limits<int>::max();
        TaskRowModel row = src;
        row.expanded = !row.has_children || (collapsed_ids_.find(row.task_id) == collapsed_ids_.end());
        const std::size_t idx = visible_rows_.size();
        id_to_visible_index_[row.task_id] = idx;
        visible_rows_.push_back(std::move(row));
        if (visible_rows_.back().has_children && !visible_rows_.back().expanded) {
            hidden_depth = visible_rows_.back().depth;
        }
    }
}

static constexpr std::size_t low_bit(std::size_t i) noexcept {
    return i & -i;
}

void TaskTreeView::rebuild_row_offsets() {
    if (is_table()) return;
    const std::size_t count = visible_rows_.size();
    row_heights_.resize(count);
    row_measured_.assign(count, 0u);
    height_sums_.assign(count + 1, 0.f);
    const float list_w = list_layout_width();
    // Build in linear time by forwarding each finished range to its parent.
    for (std::size_t i = 1; i <= count; ++i) {
        row_heights_[i - 1] = estimate_list_row_height(visible_rows_[i - 1], list_w);
        height_sums_[i] += row_heights_[i - 1];
        const std::size_t parent = i + low_bit(i);
        if (parent <= count) height_sums_[parent] += height_sums_[i];
    }
}

float TaskTreeView::row_top(std::size_t idx) const noexcept {
    if (is_table()) return static_cast<float>(idx) * kTableRowHeight;
    float sum = 0.f;
    for (std::size_t i = idx; i > 0; i -= low_bit(i)) sum += height_sums_[i];
    return sum;
}

std::size_t TaskTreeView::row_index_at_offset(float y) const noexcept {
    const auto count = visible_rows_.size();
    if (is_table()) return std::min(count, static_cast<std::size_t>(y / kTableRowHeight));
    // Find the longest prefix ending at or before y in one descent.
    std::size_t idx = 0;
    for (auto step = std::bit_floor(count); step > 0; step >>= 1) {
        const auto next = idx + step;
        if (next <= count && height_sums_[next] <= y) {
            y -= height_sums_[next];
            idx = next;
        }
    }
    return idx;
}

void TaskTreeView::update_row_height(std::size_t idx, float height) {
    const float delta = height - std::exchange(row_heights_[idx], height);
    for (std::size_t i = idx + 1; i < height_sums_.size(); i += low_bit(i)) {
        height_sums_[i] += delta;
    }
}

void TaskTreeView::measure_visible_list_rows(UiContext& c) {
    if (is_table() || visible_rows_.empty()) return;
    const auto [lo, hi] = visible_row_range();
    const float scale = safe_scale(c);
    const float list_w = list_layout_width();
    bool any_changed = false;
    for (std::size_t i = lo; i < hi; ++i) {
        if (row_measured_[i] != 0u) continue;
        row_measured_[i] = 1u;
        const float avail_w = title_available_width_for_row(visible_rows_[i], list_w);
        const auto layout = layout_wrapped_title(c, visible_rows_[i], avail_w);
        const float title_h = std::max(kTitleLineHeight, std::ceil(static_cast<float>(layout.height / scale)));
        const float meta_h = visible_rows_[i].metadata_line.empty() ? 0.f : kMetaHeight;
        const float exact_h = std::max(kMinListRowHeight, title_h + meta_h + 14.f);
        if (std::fabs(exact_h - row_heights_[i]) > 0.5f) {
            update_row_height(i, exact_h);
            any_changed = true;
        }
    }
    if (any_changed) clamp_scroll();
}

void TaskTreeView::clamp_scroll() {
    scroll_x_ = std::clamp(scroll_x_, 0.f, max_scroll_x());
    scroll_y_ = std::clamp(scroll_y_, 0.f, max_scroll_y());
}

void TaskTreeView::reveal_row(std::size_t idx) {
    const float body_h = std::max(0.f, bounds.height - header_height());
    if (idx >= visible_rows_.size() || body_h <= 0.f) return;
    const float top = row_top(idx);
    const float bottom = top + (is_table() ? kTableRowHeight : row_heights_[idx]);
    if (top < scroll_y_) scroll_to(scroll_x_, top);
    else if (bottom > scroll_y_ + body_h) scroll_to(scroll_x_, bottom - body_h);
}

void TaskTreeView::sync_widget_metadata() {
    Widget::value = current_task_id_;
    states.selected = !selected_ids_.empty();
}

bool TaskTreeView::prune_selection_to_visible() {
    bool changed = false;
    for (auto it = selected_ids_.begin(); it != selected_ids_.end();) {
        if (id_to_visible_index_.find(*it) == id_to_visible_index_.end()) {
            it = selected_ids_.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (!current_task_id_.empty()
        && id_to_visible_index_.find(current_task_id_) == id_to_visible_index_.end()) {
        current_task_id_.clear();
        changed = true;
    }
    if (!anchor_task_id_.empty()
        && id_to_visible_index_.find(anchor_task_id_) == id_to_visible_index_.end()) {
        anchor_task_id_.clear();
    }
    return changed;
}

void TaskTreeView::notify_selection_changed() {
    clear_drag_state();
    selectionChanged.emit();
}

bool TaskTreeView::select_single_index(std::size_t idx) {
    if (idx >= visible_rows_.size()) return false;
    const std::string& id = visible_rows_[idx].task_id;
    const bool same = current_task_id_ == id && selected_ids_.size() == 1
        && selected_ids_.find(id) != selected_ids_.end();
    current_task_id_ = id;
    anchor_task_id_ = id;
    selected_ids_.clear();
    selected_ids_.insert(id);
    reveal_row(idx);
    sync_widget_metadata();
    if (!same) notify_selection_changed();
    return !same;
}

bool TaskTreeView::toggle_index_selection(std::size_t idx) {
    if (idx >= visible_rows_.size()) return false;
    const std::string& id = visible_rows_[idx].task_id;
    if (selected_ids_.find(id) != selected_ids_.end()) selected_ids_.erase(id);
    else selected_ids_.insert(id);
    current_task_id_ = id;
    anchor_task_id_ = id;
    reveal_row(idx);
    sync_widget_metadata();
    notify_selection_changed();
    return true;
}

bool TaskTreeView::select_range_to_index(std::size_t idx) {
    if (idx >= visible_rows_.size()) return false;
    std::size_t anchor = find_visible_index(anchor_task_id_);
    if (anchor == kNone) anchor = find_visible_index(current_task_id_);
    if (anchor == kNone) return select_single_index(idx);
    const std::size_t lo = std::min(anchor, idx);
    const std::size_t hi = std::max(anchor, idx);
    std::unordered_set<std::string> next_sel;
    next_sel.reserve(hi - lo + 1);
    for (std::size_t i = lo; i <= hi; ++i) next_sel.insert(visible_rows_[i].task_id);
    const std::string next_cur = visible_rows_[idx].task_id;
    const bool changed = (next_sel != selected_ids_) || (next_cur != current_task_id_);
    selected_ids_ = std::move(next_sel);
    current_task_id_ = next_cur;
    reveal_row(idx);
    sync_widget_metadata();
    if (changed) notify_selection_changed();
    return changed;
}

bool TaskTreeView::ensure_row_selected_for_action(std::size_t idx) {
    if (idx >= visible_rows_.size()) return false;
    const std::string& id = visible_rows_[idx].task_id;
    if (selected_ids_.find(id) != selected_ids_.end()) {
        if (current_task_id_ == id) return false;
        current_task_id_ = id;
        sync_widget_metadata();
        notify_selection_changed();
        return true;
    }
    return select_single_index(idx);
}

bool TaskTreeView::is_valid_drop(std::string_view source_id, std::string_view target_id) const {
    if (source_id.empty() || target_id.empty() || source_id == target_id) return false;
    std::string cursor(target_id);
    const std::size_t limit = parent_by_id_.size() + 1;
    for (std::size_t steps = 0; steps < limit; ++steps) {
        const auto found = parent_by_id_.find(cursor);
        if (found == parent_by_id_.end() || found->second.empty()) return true;
        cursor = found->second;
        if (cursor == source_id) return false;
    }
    return false;
}

void TaskTreeView::update_drag_target(float x, float y) {
    const std::size_t target_idx = row_at(x, y);
    if (target_idx == kNone) {
        drop_target_id_.clear();
        drop_valid_ = false;
        return;
    }
    const RectF rbox = row_bounds(target_idx);
    const float frac = rbox.height > 0.f ? (y - rbox.y) / rbox.height : 0.5f;
    if (frac < 0.25f) drop_position_ = DropPosition::AboveItem;
    else if (frac > 0.75f) drop_position_ = DropPosition::BelowItem;
    else drop_position_ = DropPosition::OnItem;
    drop_target_id_ = visible_rows_[target_idx].task_id;
    drop_valid_ = is_valid_drop(press_task_id_, drop_target_id_);
}

void TaskTreeView::finish_drag(float x, float y) {
    update_drag_target(x, y);
    const std::string source = press_task_id_;
    const std::string target = drop_target_id_;
    const DropPosition pos = drop_position_;
    const bool valid = drop_valid_;
    clear_drag_state();
    if (valid && !source.empty() && !target.empty() && drop_handler) {
        auto handler = drop_handler;
        handler(source, target, pos);
    }
}

void TaskTreeView::clear_drag_state() {
    scroll_drag_ = ScrollAxis::None;
    thumb_grab_offset_ = 0.f;
    resizing_col_ = -1;
    resize_start_x_ = resize_start_width_ = 0.f;
    press_x_ = press_y_ = 0.f;
    drop_position_ = DropPosition::OnItem;
    dragging_ = false;
    press_task_id_.clear();
    drop_target_id_.clear();
    drop_valid_ = false;
    states.pressed = false;
}

SizeF TaskTreeView::measure(float availW, float availH) {
    const float nat_w = is_table() ? total_columns_width() : 420.f;
    const float w = (availW > 0.f && std::isfinite(availW)) ? std::min(availW, nat_w) : nat_w;
    const float nat_h = header_height() + std::min(total_content_height(), 320.f);
    const float h = (availH > 0.f && std::isfinite(availH)) ? std::min(availH, nat_h) : nat_h;
    return sized({std::max(160.f, w), std::max(header_height() + kMinListRowHeight, h)});
}

void TaskTreeView::arrange(RectF box) {
    const bool width_changed = std::fabs(box.width - bounds.width) > 0.5f;
    setBounds(box);
    if (width_changed && !is_table()) rebuild_row_offsets();
    clamp_scroll();
}

CursorShape TaskTreeView::cursorShape() const {
    if (!interactive()) return CursorShape::Default;
    if (resizing_col_ >= 0) return CursorShape::ResizeEW;
    if (dragging_) return CursorShape::Grabbing;
    if (!hovered) return CursorShape::Default;
    if (hover_resize_col_ >= 0) return CursorShape::ResizeEW;
    return hovered_row_ != kNone ? CursorShape::Pointer : CursorShape::Default;
}

std::optional<AtlasRegion> TaskTreeView::resolve_project_icon(UiContext& c,
                                                              const std::string& path) {
    if (path.empty()) return std::nullopt;
    auto it = icon_cache_.find(path);
    if (it == icon_cache_.end()) {
        if (icon_cache_.size() >= kMaxIconCacheEntries) icon_cache_.clear();
        CachedIcon entry;
        entry.attempted = true;
        entry.sprite_key = "todobench/project_icon/" + path;
        const unsigned px = static_cast<unsigned>(
            std::max(16.f, std::round(kProjectIconSize * safe_scale(c))));
        if (auto img = decode_project_icon(path, px)) {
            entry.loaded = true;
            entry.image = std::move(*img);
        }
        it = icon_cache_.emplace(path, std::move(entry)).first;
    }
    if (!it->second.loaded) return std::nullopt;
    if (auto existing = c.sprites.find(it->second.sprite_key)) return existing;
    return c.sprites.get(it->second.sprite_key, it->second.image);
}

void TaskTreeView::paint_indent_guides(Painter& p, UiContext& c, int depth, RectF cell) const {
    for (int d = 0; d < depth; ++d) {
        const float gx = cell.x + 12.f + static_cast<float>(d) * kIndentWidth;
        c.fill(p, {gx, cell.y, 1.f, cell.height}, c.theme.divider);
    }
}

void TaskTreeView::paint_row_controls(Painter& p, UiContext& c, std::size_t idx, RectF cell,
                                      Color fg, bool selected) {
    const auto& row = visible_rows_[idx];
    paint_indent_guides(p, c, static_cast<int>(row_indent(row, cell.width) / kIndentWidth), cell);
    const RectF chev = chevron_rect(idx);
    if (row.has_children) {
        auto& mask = row.expanded ? chevron_down_mask_ : chevron_right_mask_;
        mask.draw(p, c, nuski::ui::inset(chev, 2.f, 2.f), fg);
    }
    const RectF check = completion_rect(idx);
    paint_completion_box(p, c, check, row.status, row.completed,
                         hovered && hovered_check_row_ == idx, check_mask_);
    const RectF menu = menu_rect(idx);
    if (hovered && hovered_menu_row_ == idx) {
        c.fill(p, menu, selected ? c.theme.accentHover : c.theme.surfaceHover, 4.f);
    }
    paint_overflow_dots(p, c, menu, selected ? fg : c.theme.textSecondary);
}

void TaskTreeView::paint_list_row(Painter& p, UiContext& c, std::size_t idx) {
    const auto& t = c.theme;
    const auto& row = visible_rows_[idx];
    const RectF rbox = row_bounds(idx);
    const bool selected = selected_ids_.find(row.task_id) != selected_ids_.end();
    const bool hot = hovered && hovered_row_ == idx;
    c.fill(p, rbox, resolve_row_bg(t, row, selected, hot, false, idx));
    const Color fg = resolve_row_fg(t, row, selected);
    paint_row_controls(p, c, idx, rbox, fg, selected);

    const RectF check = completion_rect(idx);
    const RectF menu = menu_rect(idx);
    float text_x = check.right() + 7.f;
    if (auto region = resolve_project_icon(c, row.project_icon_path)) {
        const RectF icon_box{text_x, rbox.y + (rbox.height - kProjectIconSize) * 0.5f,
                             kProjectIconSize, kProjectIconSize};
        p.drawSprite(c.physical(icon_box), *region);
        text_x += kProjectIconSize + kIconGap;
    }
    const float text_w = std::max(20.f, menu.x - text_x - 6.f);
    const RectF title_box{text_x, rbox.y + 6.f, text_w, std::max(kTitleLineHeight, rbox.height - 12.f)};
    const float title_bottom = paint_wrapped_title(p, c, title_box, row, fg);
    if (!row.metadata_line.empty()) {
        const RectF meta_box{text_x, title_bottom + 2.f, text_w, 16.f};
        c.text(p, meta_box, row.metadata_line, selected ? fg : t.textSecondary, kMetaFontSize, false, true);
    }
    if (states.focused && row.task_id == current_task_id_ && c.focusVisible()) {
        c.outline(p, nuski::ui::inset(rbox, 1.f, 1.f), t.focusRing, 3.f, 1.5f);
    }
    c.fill(p, {rbox.x, rbox.bottom() - 1.f, rbox.width, 1.f}, t.divider);
}

void TaskTreeView::paint_table_cell(Painter& p, UiContext& c, std::size_t idx, int col,
                                    RectF cell, Color fg, bool selected) {
    const auto& row = visible_rows_[idx];
    if (col == kTitleColumn) {
        paint_row_controls(p, c, idx, cell, fg, selected);
        const RectF check = completion_rect(idx);
        const RectF menu = menu_rect(idx);
        float text_x = check.right() + 7.f;
        if (auto region = resolve_project_icon(c, row.project_icon_path)) {
            const RectF icon_box{text_x, cell.y + (cell.height - kProjectIconSize) * 0.5f,
                                 kProjectIconSize, kProjectIconSize};
            p.drawSprite(c.physical(icon_box), *region);
            text_x += kProjectIconSize + kIconGap;
        }
        const RectF text_box{text_x, cell.y, std::max(20.f, menu.x - text_x - 6.f), cell.height};
        paint_styled_single_line(p, c, text_box, row.title, kTableFontSize, fg,
                                 row.bold, row.italic, row.strikethrough);
        return;
    }
    if (col == kStatusColumn) {
        const Color col_fg = selected ? fg : status_color(row.status);
        c.text(p, nuski::ui::inset(cell, 8.f, 0.f), status_label(row.status), col_fg, kTableFontSize, false, true);
        return;
    }
    if (col == kPriorityColumn) {
        c.text(p, nuski::ui::inset(cell, 8.f, 0.f), priority_label(row.priority), fg, kTableFontSize, false, true);
        return;
    }
    if (col == kDueColumn) {
        c.text(p, nuski::ui::inset(cell, 8.f, 0.f), row.due_iso, fg, kTableFontSize, false, true);
        return;
    }
    if (col == kTagsColumn) {
        paint_tag_cell(p, c, cell, row, fg);
        return;
    }
    if (col == kProjectColumn) {
        c.text(p, nuski::ui::inset(cell, 8.f, 0.f), row.project_name, fg, kTableFontSize, false, true);
    }
}

void TaskTreeView::paint_table_row(Painter& p, UiContext& c, std::size_t idx) {
    const auto& t = c.theme;
    const auto& row = visible_rows_[idx];
    const RectF rbox = row_bounds(idx);
    const bool selected = selected_ids_.find(row.task_id) != selected_ids_.end();
    const bool hot = hovered && hovered_row_ == idx;
    c.fill(p, rbox, resolve_row_bg(t, row, selected, hot, true, idx));
    const Color fg = resolve_row_fg(t, row, selected);
    for (std::size_t vis_i = 0; vis_i < visible_columns_.size(); ++vis_i) {
        const int col = visible_columns_[vis_i];
        const RectF cell{bounds.x + col_offsets_[vis_i] - scroll_x_, rbox.y,
                         column_widths_[static_cast<std::size_t>(col)], rbox.height};
        if (cell.right() < bounds.x || cell.x > bounds.right()) continue;
        paint_table_cell(p, c, idx, col, cell, fg, selected);
    }
    if (states.focused && row.task_id == current_task_id_ && c.focusVisible()) {
        c.outline(p, nuski::ui::inset(rbox, 1.f, 1.f), t.focusRing, 2.f, 1.5f);
    }
    c.fill(p, {rbox.x, rbox.bottom() - 1.f, rbox.width, 1.f}, t.divider);
}

void TaskTreeView::paint_body(Painter& p, UiContext& c) {
    const RectF body = body_rect();
    if (body.empty()) return;
    measure_visible_list_rows(c);
    p.pushClip(c.physical(body));
    const auto [lo, hi] = visible_row_range();
    for (std::size_t i = lo; i < hi; ++i) {
        if (is_table()) paint_table_row(p, c, i);
        else paint_list_row(p, c, i);
    }
    if (dragging_ && drop_valid_) paint_drop_indicator(p, c);
    p.popClip();
}

void TaskTreeView::paint_header(Painter& p, UiContext& c) {
    if (!is_table()) return;
    const float hdr_h = std::min(kTableHeaderHeight, bounds.height);
    if (hdr_h <= 0.f) return;
    const RectF hdr{bounds.x, bounds.y, bounds.width, hdr_h};
    c.fill(p, hdr, c.theme.surfaceRaised);
    p.pushClip(c.physical(hdr));
    for (std::size_t i = 0; i < visible_columns_.size(); ++i) {
        const int col = visible_columns_[i];
        const RectF cell = header_cell_rect(i);
        if (cell.right() < bounds.x || cell.x > bounds.right()) continue;
        c.text(p, nuski::ui::inset(cell, 10.f, 0.f), kColumnTitles[static_cast<std::size_t>(col)],
               c.theme.text, kTableFontSize, false, true);
        const Color sep = (hover_resize_col_ == col || resizing_col_ == col)
            ? c.theme.accent
            : c.theme.divider;
        c.fill(p, {cell.right() - 1.f, cell.y + 6.f, 1.f, std::max(0.f, cell.height - 12.f)}, sep);
    }
    p.popClip();
    c.fill(p, {bounds.x, hdr.bottom() - 1.f, bounds.width, 1.f}, c.theme.borderStrong);
}

void TaskTreeView::paint_drop_indicator(Painter& p, UiContext& c) const {
    const std::size_t idx = find_visible_index(drop_target_id_);
    if (idx == kNone) return;
    const RectF rbox = row_bounds(idx);
    const Color accent = c.theme.accent;
    if (drop_position_ == DropPosition::OnItem) {
        Color tint = accent;
        tint.a = 36;
        c.fill(p, nuski::ui::inset(rbox, 2.f, 1.f), tint, 4.f);
        c.outline(p, nuski::ui::inset(rbox, 2.f, 1.f), accent, 4.f, 2.f);
        return;
    }
    const float line_y = drop_position_ == DropPosition::AboveItem ? rbox.y : rbox.bottom() - 2.f;
    c.fill(p, {bounds.x + 6.f, line_y, std::max(0.f, bounds.width - 12.f), 2.f}, accent, 1.f);
    c.fill(p, {bounds.x + 4.f, line_y - 2.f, 6.f, 6.f}, accent, 3.f);
}

TaskTreeView::Scrollbar TaskTreeView::scrollbar(ScrollAxis axis) const noexcept {
    const bool vertical = axis == ScrollAxis::Vertical;
    const float maximum = vertical ? max_scroll_y() : max_scroll_x();
    if (maximum <= 0.f) return {};
    const RectF body = body_rect();
    const float viewport = vertical ? body.height : body.width;
    const float other_max = vertical ? max_scroll_x() : max_scroll_y();
    const float inset = kScrollbarThickness + 2.f;
    const float length = viewport - (other_max > 0.f ? inset : 0.f);
    if (length <= 20.f || body.empty()) return {};

    const float size = std::max(20.f, length * viewport / (viewport + maximum));
    const float offset = (length - size) * ((vertical ? scroll_y_ : scroll_x_) / maximum);
    if (vertical) {
        const float x = body.right() - inset;
        return {{x, body.y, inset, length}, {x, body.y + offset, kScrollbarThickness, size}};
    }
    const float y = body.bottom() - inset;
    return {{body.x, y, length, inset}, {body.x + offset, y, size, kScrollbarThickness}};
}

TaskTreeView::ScrollAxis TaskTreeView::scrollbar_at(float x, float y) const noexcept {
    if (!clippedBounds.empty() && !nuski::ui::contains(clippedBounds, x, y)) return ScrollAxis::None;
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto track = scrollbar(axis).track;
        if (!track.empty() && nuski::ui::contains(track, x, y)) return axis;
    }
    return ScrollAxis::None;
}

void TaskTreeView::begin_scroll(ScrollAxis axis, float x, float y) {
    scroll_drag_ = axis;
    states.pressed = true;
    const auto thumb = scrollbar(axis).thumb;
    const bool vertical = axis == ScrollAxis::Vertical;
    const float grab = vertical ? y - thumb.y : x - thumb.x;
    const float size = vertical ? thumb.height : thumb.width;
    if (grab >= 0.f && grab <= size) {
        thumb_grab_offset_ = grab;
    } else {
        thumb_grab_offset_ = size * 0.5f;
        drag_scrollbar(x, y);
    }
}

void TaskTreeView::drag_scrollbar(float x, float y) {
    const auto [track, thumb] = scrollbar(scroll_drag_);
    const bool vertical = scroll_drag_ == ScrollAxis::Vertical;
    const float travel = vertical ? track.height - thumb.height : track.width - thumb.width;
    if (travel <= 0.f) return;
    const float offset = (vertical ? y - track.y : x - track.x) - thumb_grab_offset_;
    const float fraction = std::clamp(offset / travel, 0.f, 1.f);
    if (vertical) scroll_y_ = fraction * max_scroll_y();
    else scroll_x_ = fraction * max_scroll_x();
}

void TaskTreeView::paint_scrollbars(Painter& p, UiContext& c) const {
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto thumb = scrollbar(axis).thumb;
        if (!thumb.empty()) c.fill(p, thumb, c.theme.scrollbar, 3.f);
    }
}

void TaskTreeView::paint(Painter& p, UiContext& c) {
    c.fill(p, bounds, c.theme.surface, 6.f);
    paint_body(p, c);
    paint_header(p, c);
    paint_scrollbars(p, c);
    c.outline(p, bounds, c.theme.border, 6.f);
}

bool TaskTreeView::handle_row_control_click(const PointerButtonEvent& e, std::size_t idx) {
    const auto& row = visible_rows_[idx];
    const bool disclosure = row.has_children && nuski::ui::contains(chevron_rect(idx), e.x, e.y);
    const bool completion = nuski::ui::contains(completion_rect(idx), e.x, e.y);
    const RectF menu = menu_rect(idx);
    if (!disclosure && !completion && !nuski::ui::contains(menu, e.x, e.y)) return false;
    if (e.clickCount >= 2) return true;

    const std::string task_id = row.task_id;
    WeakRef<TaskTreeView> self(*this);
    if (disclosure) {
        set_expanded(task_id, !row.expanded);
        if (self.alive()) ensure_row_selected_for_action(find_visible_index(task_id));
        return true;
    }
    ensure_row_selected_for_action(idx);
    if (!self.alive() || current_task_id_ != task_id) return true;
    clear_drag_state();
    if (completion) completionRequested.emit(task_id);
    else menuRequested.emit(task_id, menu);
    return true;
}

bool TaskTreeView::handle_row_body_click(const PointerButtonEvent& e, std::size_t idx) {
    const std::string task_id = visible_rows_[idx].task_id;
    const bool ctrl = (e.mods & (nuski::window::ModCtrl | nuski::window::ModSuper)) != 0u;
    const bool shift = (e.mods & nuski::window::ModShift) != 0u;
    WeakRef<TaskTreeView> self(*this);

    if (shift && !anchor_task_id_.empty()) select_range_to_index(idx);
    else if (ctrl) toggle_index_selection(idx);
    else select_single_index(idx);
    if (!self.alive()) return true;

    if (e.clickCount >= 2) {
        if (current_task_id_ != task_id) return true;
        clear_drag_state();
        detailsRequested.emit(task_id);
        return true;
    }
    if (drag_enabled_ && find_visible_index(task_id) != kNone) {
        press_task_id_ = task_id;
        press_x_ = e.x;
        press_y_ = e.y;
        dragging_ = false;
        states.pressed = true;
    }
    return true;
}

bool TaskTreeView::handle_left_press(const PointerButtonEvent& e) {
    if (const int col = resize_handle_at(e.x, e.y); col >= 0) {
        resizing_col_ = col;
        resize_start_x_ = e.x;
        resize_start_width_ = column_widths_[static_cast<std::size_t>(col)];
        states.pressed = true;
        return true;
    }
    if (is_table() && e.y >= bounds.y && e.y < bounds.y + kTableHeaderHeight) return true;
    const std::size_t idx = row_at(e.x, e.y);
    if (idx == kNone) return false;
    if (handle_row_control_click(e, idx)) return true;
    return handle_row_body_click(e, idx);
}

bool TaskTreeView::handle_right_press(const PointerButtonEvent& e) {
    const std::size_t idx = row_at(e.x, e.y);
    if (idx == kNone) return false;
    const std::string task_id = visible_rows_[idx].task_id;
    RectF anchor = row_bounds(idx).intersected(body_rect());
    if (!clippedBounds.empty()) anchor = anchor.intersected(clippedBounds);
    WeakRef<TaskTreeView> self(*this);
    ensure_row_selected_for_action(idx);
    if (!self.alive() || current_task_id_ != task_id) return true;
    clear_drag_state();
    menuRequested.emit(task_id, anchor);
    return true;
}

bool TaskTreeView::onPointer(const PointerButtonEvent& e, UiContext& c) {
    if (!e.pressed) {
        if (e.button != MouseButton::Left) return false;
        if (dragging_) {
            finish_drag(e.x, e.y);
            return true;
        }
        const bool handled = resizing_col_ >= 0 || scroll_drag_ != ScrollAxis::None;
        clear_drag_state();
        return handled;
    }
    if (e.button != MouseButton::Left && e.button != MouseButton::Right) return false;
    clear_drag_state();
    WeakRef<TaskTreeView> self(*this);
    c.focus(this);
    if (!self.alive()) return true;
    const auto axis = scrollbar_at(e.x, e.y);
    if (axis != ScrollAxis::None) {
        if (e.button == MouseButton::Left) begin_scroll(axis, e.x, e.y);
        return true;
    }
    if (e.button == MouseButton::Right) return handle_right_press(e);
    return handle_left_press(e);
}

bool TaskTreeView::onMove(const PointerMoveEvent& e, UiContext&) {
    if (scroll_drag_ != ScrollAxis::None) {
        drag_scrollbar(e.x, e.y);
        return true;
    }
    if (resizing_col_ >= 0) {
        set_column_width(resizing_col_, resize_start_width_ + (e.x - resize_start_x_));
        return true;
    }
    if (drag_enabled_ && !press_task_id_.empty()) {
        if (!dragging_) {
            const float dx = e.x - press_x_;
            const float dy = e.y - press_y_;
            if (dx * dx + dy * dy >= kDragThresholdSq) dragging_ = true;
        }
        if (dragging_) {
            update_drag_target(e.x, e.y);
            return true;
        }
        return false;
    }
    return update_hover(e.x, e.y);
}

bool TaskTreeView::update_hover(float x, float y) {
    const int prev_resize = std::exchange(hover_resize_col_, resize_handle_at(x, y));
    const std::size_t next_row = row_at(x, y);
    const std::size_t prev_row = std::exchange(hovered_row_, next_row);
    const std::size_t next_menu = (next_row != kNone && nuski::ui::contains(menu_rect(next_row), x, y))
        ? next_row : kNone;
    const std::size_t next_check = (next_row != kNone && nuski::ui::contains(completion_rect(next_row), x, y))
        ? next_row : kNone;
    const std::size_t prev_menu = std::exchange(hovered_menu_row_, next_menu);
    const std::size_t prev_check = std::exchange(hovered_check_row_, next_check);
    tooltip = next_row != kNone ? visible_rows_[next_row].tooltip : std::string{};
    return prev_resize != hover_resize_col_ || prev_row != hovered_row_
        || prev_menu != hovered_menu_row_ || prev_check != hovered_check_row_;
}

bool TaskTreeView::canConsumeScroll(float dx, float dy) const {
    return axis_has_room(dx, scroll_x_, max_scroll_x())
        || axis_has_room(dy, scroll_y_, max_scroll_y());
}

bool TaskTreeView::onScroll(const ScrollEvent& e, UiContext&) {
    float dx = e.deltaX;
    float dy = e.deltaY;
    if ((e.mods & nuski::window::ModShift) != 0u && dx == 0.f && dy != 0.f && max_scroll_x() > 0.f) {
        dx = dy;
        dy = 0.f;
    }
    const float prev_x = scroll_x_;
    const float prev_y = scroll_y_;
    scroll_to(scroll_x_ + dx, scroll_y_ + dy);
    return scroll_x_ != prev_x || scroll_y_ != prev_y;
}

bool TaskTreeView::handle_vertical_key(const KeyEvent& e, std::size_t cur) {
    const auto target = vertical_target_index(e.key, cur, visible_rows_.size(), page_row_count());
    if (!target) return false;
    if ((e.mods & nuski::window::ModShift) != 0u) {
        if (anchor_task_id_.empty()) {
            anchor_task_id_ = cur != kNone ? visible_rows_[cur].task_id
                                           : visible_rows_[*target].task_id;
        }
        select_range_to_index(*target);
    } else {
        select_single_index(*target);
    }
    return true;
}

bool TaskTreeView::handle_horizontal_key(Key key, std::size_t cur) {
    if (cur >= visible_rows_.size()) return false;
    const auto& row = visible_rows_[cur];
    if (key == Key::Right) {
        if (!row.has_children) return false;
        if (!row.expanded) return set_expanded(row.task_id, true);
        if (cur + 1 < visible_rows_.size() && visible_rows_[cur + 1].depth > row.depth) {
            select_single_index(cur + 1);
            return true;
        }
        return false;
    }
    if (key != Key::Left) return false;
    if (row.has_children && row.expanded) return set_expanded(row.task_id, false);
    const std::size_t parent_idx = find_visible_parent(cur);
    if (parent_idx == kNone) return false;
    select_single_index(parent_idx);
    return true;
}

bool TaskTreeView::onKey(const KeyEvent& e, UiContext& ctx) {
    if (visible_rows_.empty()) return false;
    if (e.key == Key::A && (e.mods & (nuski::window::ModCtrl | nuski::window::ModSuper)) != 0u) {
        select_all();
        return true;
    }
    const std::size_t cur = find_visible_index(current_task_id_);
    if (e.key == Key::Space && completion_key_enabled_ && cur != kNone && !e.repeat) {
        clear_drag_state();
        completionRequested.emit(visible_rows_[cur].task_id);
        return true;
    }
    if (e.key == Key::Return && cur != kNone) {
        clear_drag_state();
        detailsRequested.emit(visible_rows_[cur].task_id);
        return true;
    }
    if (e.key == Key::F10 && (e.mods & nuski::window::ModShift) != 0u && cur != kNone) {
        clear_drag_state();
        ctx.setFocusVisible(true);
        menuRequested.emit(visible_rows_[cur].task_id, menu_rect(cur));
        return true;
    }
    if (handle_vertical_key(e, cur)) return true;
    return handle_horizontal_key(e.key, cur);
}

void TaskTreeView::onCancel() {
    clear_drag_state();
    hover_resize_col_ = -1;
    hovered_row_ = kNone;
    hovered_menu_row_ = kNone;
    hovered_check_row_ = kNone;
    Widget::onCancel();
}

}  // namespace todobench
