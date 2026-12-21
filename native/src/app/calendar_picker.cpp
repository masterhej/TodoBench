// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/calendar_picker.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace todobench {
namespace {

constexpr std::array<std::string_view, 12> kMonthNames{
    "January", "February", "March",     "April",   "May",      "June",
    "July",    "August",   "September", "October", "November", "December",
};

constexpr std::array<std::string_view, 7> kWeekdayNames{
    "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun",
};

std::string format_month_year(int year, int month) {
    const int clamped_month = std::clamp(month, 1, 12);
    return std::string(kMonthNames[static_cast<std::size_t>(clamped_month - 1)]) + " " +
           std::to_string(year);
}

std::vector<nuski::ui::GridTrack> seven_equal_columns() {
    return std::vector<nuski::ui::GridTrack>(7, nuski::ui::GridTrack::fr(1.f));
}

std::optional<CivilDate> navigation_target(nuski::window::Key key, CivilDate focused,
                                           int display_year, int display_month) {
    using nuski::window::Key;
    switch (key) {
    case Key::Left:
        return focused.add_days(-1);
    case Key::Right:
        return focused.add_days(1);
    case Key::Up:
        return focused.add_days(-7);
    case Key::Down:
        return focused.add_days(7);
    case Key::PageUp:
        return focused.add_months_clamped(-1);
    case Key::PageDown:
        return focused.add_months_clamped(1);
    case Key::Home:
        return CivilDate{display_year, display_month, 1};
    case Key::End:
        return CivilDate{display_year, display_month,
                         CivilDate::days_in_month(display_year, display_month)};
    default:
        return std::nullopt;
    }
}

class WeekdayCell final : public nuski::ui::Widget {
public:
    explicit WeekdayCell(std::string label)
        : Widget(nuski::ui::SemanticRole::Label, std::move(label)) {}

    nuski::ui::SizeF measure(float, float) override { return sized({34.f, 22.f}); }

    void paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) override {
        ctx.text(painter, bounds, accessibleName, ctx.theme.textSecondary, 12.f, true, false);
    }
};

}  // namespace

class CalendarPicker::DayButton final : public nuski::ui::Button {
public:
    DayButton() : Button({}, nuski::ui::ButtonVariant::Ghost) {
        minSize = {32.f, 28.f};
    }

    void configure(CivilDate cell_date, bool in_month, bool is_today,
                   bool is_selected, bool is_cursor) {
        date_ = cell_date;
        in_month_ = in_month;
        is_today_ = is_today;
        is_selected_ = is_selected;
        is_cursor_ = is_cursor;
        states.enabled = cell_date.valid();
        states.selected = is_selected;
        accessibleName = cell_date.valid() ? std::to_string(cell_date.day) : std::string{};
        tooltip = cell_date.valid() ? cell_date.format_iso_date() : std::string{};
    }

    CivilDate date() const noexcept { return date_; }

    nuski::ui::SizeF measure(float, float) override { return sized({34.f, 30.f}); }

    void paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) override {
        const auto& t = ctx.theme;
        if (!states.enabled) {
            return;
        }
        paint_cell_background(painter, ctx);
        if (is_today_ && !is_selected_) {
            ctx.outline(painter, nuski::ui::inset(bounds, 1.f, 1.f), t.accent, 6.f, 1.5f);
        }
        if (is_cursor_ && !is_selected_) {
            ctx.outline(painter, bounds, t.focusRing, 6.f, 1.f);
        }
        ctx.text(painter, bounds, accessibleName, cell_foreground(ctx), 13.f, true, false);
    }

private:
    void paint_cell_background(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) const {
        const auto& t = ctx.theme;
        if (is_selected_) {
            const auto bg = states.pressed ? t.accentPressed : (hovered ? t.accentHover : t.accent);
            ctx.fill(painter, bounds, bg, 6.f);
            return;
        }
        if (states.pressed) {
            ctx.fill(painter, bounds, t.surfacePressed, 6.f);
        } else if (hovered) {
            ctx.fill(painter, bounds, t.surfaceHover, 6.f);
        } else if (is_cursor_) {
            ctx.fill(painter, bounds, t.selection, 6.f);
        }
    }

    nuski::Color cell_foreground(const nuski::ui::UiContext& ctx) const {
        const auto& t = ctx.theme;
        if (is_selected_) {
            return t.onAccent;
        }
        if (!in_month_) {
            return t.textMuted;
        }
        return is_today_ ? t.link : t.text;
    }

    CivilDate date_{};
    bool in_month_{true};
    bool is_today_{false};
    bool is_selected_{false};
    bool is_cursor_{false};
};

CalendarPicker::CalendarPicker(CivilDate initial)
    : FlexBox(nuski::ui::Direction::Column, 8.f, 12.f) {
    role = nuski::ui::SemanticRole::Dialog;
    accessibleName = "Calendar picker";
    states.focusable = true;
    minSize = {264.f, 0.f};
    preferred.width = 280.f;

    const CivilDate anchor = initial.valid() ? initial : CivilDate::current_local_date();
    selected_date_ = initial.valid() ? initial : CivilDate{};
    focused_date_ = anchor.valid() ? anchor : CivilDate{2026, 1, 1};
    display_year_ = focused_date_.year;
    display_month_ = focused_date_.month;

    build_header();
    build_weekday_row();
    build_day_grid();
    build_footer();
    refresh_grid();
}

void CalendarPicker::build_header() {
    auto& header = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
    header.align = nuski::ui::Align::Center;

    auto& prev = header.emplace<nuski::ui::Button>("<", nuski::ui::ButtonVariant::Ghost);
    prev.semanticId = "calendar_picker/prev_month";
    prev.tooltip = "Previous month";
    prev.preferred = {30.f, 30.f};
    prev.flexShrink = 0.f;
    keep(prev.clicked.connect(nuski::WeakRef<CalendarPicker>(*this),
                              [](CalendarPicker& picker) { picker.step_month(-1); }));

    auto& title_box = header.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 0.f);
    title_box.justify = nuski::ui::Justify::Center;
    title_box.align = nuski::ui::Align::Center;
    title_box.flexGrow = 1.f;
    month_label_ = &title_box.emplace<nuski::ui::Label>("", 14.f, false);
    month_label_->semanticId = "calendar_picker/month_label";

    auto& next = header.emplace<nuski::ui::Button>(">", nuski::ui::ButtonVariant::Ghost);
    next.semanticId = "calendar_picker/next_month";
    next.tooltip = "Next month";
    next.preferred = {30.f, 30.f};
    next.flexShrink = 0.f;
    keep(next.clicked.connect(nuski::WeakRef<CalendarPicker>(*this),
                              [](CalendarPicker& picker) { picker.step_month(1); }));
}

void CalendarPicker::build_weekday_row() {
    auto& row = emplace<nuski::ui::GridBox>(seven_equal_columns(), 2.f);
    for (std::size_t i = 0; i < kWeekdayNames.size(); ++i) {
        auto& cell = row.emplace<WeekdayCell>(std::string(kWeekdayNames[i]));
        cell.semanticId = "calendar_picker/weekday_" + std::to_string(i + 1);
    }
}

void CalendarPicker::build_day_grid() {
    auto& grid = emplace<nuski::ui::GridBox>(seven_equal_columns(), 2.f);
    for (std::size_t i = 0; i < day_buttons_.size(); ++i) {
        auto& button = grid.emplace<DayButton>();
        button.semanticId = "calendar_picker/day_" + std::to_string(i);
        day_buttons_[i] = &button;
        keep(button.clicked.connect(nuski::WeakRef<CalendarPicker>(*this),
                                    [i](CalendarPicker& picker) {
                                        const auto chosen = picker.day_buttons_[i]->date();
                                        if (chosen.valid()) {
                                            picker.choose_date(chosen);
                                        }
                                    }));
    }
}

void CalendarPicker::build_footer() {
    auto& footer = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
    footer.justify = nuski::ui::Justify::SpaceBetween;

    auto& today_btn = footer.emplace<nuski::ui::Button>("Today", nuski::ui::ButtonVariant::Tonal);
    today_btn.semanticId = "calendar_picker/today";
    keep(today_btn.clicked.connect(nuski::WeakRef<CalendarPicker>(*this),
                                   [](CalendarPicker& picker) {
                                       picker.choose_date(CivilDate::current_local_date());
                                   }));

    auto& clear_btn = footer.emplace<nuski::ui::Button>("Clear", nuski::ui::ButtonVariant::Ghost);
    clear_btn.semanticId = "calendar_picker/clear";
    keep(clear_btn.clicked.connect(nuski::WeakRef<CalendarPicker>(*this),
                                   [](CalendarPicker& picker) { picker.clear_date(); }));
}

void CalendarPicker::set_selected_date(CivilDate date) {
    selected_date_ = date.valid() ? date : CivilDate{};
    if (selected_date_.valid()) {
        focused_date_ = selected_date_;
        display_year_ = selected_date_.year;
        display_month_ = selected_date_.month;
    }
    refresh_grid();
}

void CalendarPicker::show_month(int year, int month) {
    const int clamped_year = std::clamp(year, 1, 9999);
    const int clamped_month = std::clamp(month, 1, 12);
    display_year_ = clamped_year;
    display_month_ = clamped_month;
    const int max_day = CivilDate::days_in_month(display_year_, display_month_);
    const int day = focused_date_.valid() ? std::min(focused_date_.day, max_day) : 1;
    focused_date_ = CivilDate{display_year_, display_month_, day};
    refresh_grid();
}

void CalendarPicker::step_month(int delta) {
    const CivilDate base{display_year_, display_month_, 1};
    const CivilDate shifted = base.add_months_clamped(delta);
    if (!shifted.valid()) {
        return;
    }
    show_month(shifted.year, shifted.month);
}

void CalendarPicker::refresh_grid() {
    if (month_label_ != nullptr) {
        month_label_->accessibleName = format_month_year(display_year_, display_month_);
    }
    const CivilDate today = CivilDate::current_local_date();
    const CivilDate first_of_month{display_year_, display_month_, 1};
    const int leading = first_of_month.valid() ? first_of_month.iso_weekday() - 1 : 0;
    for (std::size_t i = 0; i < day_buttons_.size(); ++i) {
        const int offset = static_cast<int>(i) - leading;
        const CivilDate cell_date = first_of_month.add_days(offset);
        const bool in_month =
            cell_date.valid() && cell_date.year == display_year_ && cell_date.month == display_month_;
        const bool is_today = cell_date.valid() && cell_date == today;
        const bool is_selected =
            cell_date.valid() && selected_date_.valid() && cell_date == selected_date_;
        const bool is_cursor =
            cell_date.valid() && focused_date_.valid() && cell_date == focused_date_;
        day_buttons_[i]->configure(cell_date, in_month, is_today, is_selected, is_cursor);
    }
}

void CalendarPicker::move_focus_to(CivilDate target) {
    if (!target.valid()) {
        return;
    }
    focused_date_ = target;
    display_year_ = target.year;
    display_month_ = target.month;
    refresh_grid();
}

void CalendarPicker::choose_date(CivilDate chosen) {
    if (!chosen.valid()) {
        return;
    }
    selected_date_ = chosen;
    focused_date_ = chosen;
    display_year_ = chosen.year;
    display_month_ = chosen.month;
    refresh_grid();
    const CivilDate result = chosen;
    dateSelected.emit(result);
    close_popup();
}

void CalendarPicker::clear_date() {
    selected_date_ = CivilDate{};
    refresh_grid();
    const CivilDate cleared{};
    dateSelected.emit(cleared);
    close_popup();
}

void CalendarPicker::close_popup() {
    auto* stack = nuski::ui::OverlayStack::ancestor(*this);
    if (stack == nullptr || stack->top() != this) {
        return;
    }
    context().invoke([&](nuski::ui::UiContext& ui_ctx) { stack->close(ui_ctx); });
}

void CalendarPicker::paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) {
    ctx.fill(painter, bounds, ctx.theme.surfaceRaised, 10.f);
    ctx.outline(painter, bounds, ctx.theme.border, 10.f);
}

bool CalendarPicker::onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) {
    if (!event.pressed) return false;
    using nuski::window::Key;
    if (const auto target =
            navigation_target(event.key, focused_date_, display_year_, display_month_)) {
        move_focus_to(*target);
        return true;
    }
    if (event.key == Key::Return || event.key == Key::Space) {
        choose_date(focused_date_);
        return true;
    }
    if (event.key == Key::Escape) {
        if (auto* stack = nuski::ui::OverlayStack::ancestor(*this); stack && stack->top() == this) {
            stack->close(ctx);
            return true;
        }
    }
    return false;
}

CalendarPicker& open_calendar_picker(nuski::ui::OverlayStack& overlays,
                                     nuski::ui::UiContext& ctx,
                                     nuski::gfx::RectF anchor,
                                     CivilDate initial,
                                     std::function<void(CivilDate)> on_selected) {
    auto picker = std::make_unique<CalendarPicker>(initial);
    picker->semanticId = "calendar_picker";
    auto& ref = static_cast<CalendarPicker&>(overlays.push(std::move(picker), ctx, anchor));
    ref.keep(ref.dateSelected.connect(
        [callback = std::move(on_selected)](CivilDate chosen) {
            if (callback) {
                callback(chosen);
            }
        }));
    return ref;
}

}  // namespace todobench
