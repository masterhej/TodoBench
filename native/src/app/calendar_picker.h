// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/time_types.h"

#include <nuski/core/signal.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/layout.h>

#include <array>
#include <functional>

namespace todobench {

class CalendarPicker final : public nuski::ui::FlexBox {
public:
    explicit CalendarPicker(CivilDate initial = {});

    CivilDate selected_date() const noexcept { return selected_date_; }
    CivilDate focused_date() const noexcept { return focused_date_; }
    int displayed_year() const noexcept { return display_year_; }
    int displayed_month() const noexcept { return display_month_; }

    void set_selected_date(CivilDate date);
    void show_month(int year, int month);
    void step_month(int delta);

    nuski::Signal<CivilDate> dateSelected;

    void paint(nuski::ui::Painter& painter, nuski::ui::UiContext& ctx) override;
    bool onKey(const nuski::ui::KeyEvent& event, nuski::ui::UiContext& ctx) override;

private:
    class DayButton;

    void build_header();
    void build_weekday_row();
    void build_day_grid();
    void build_footer();
    void refresh_grid();
    void move_focus_to(CivilDate target);
    void choose_date(CivilDate chosen);
    void clear_date();
    void close_popup();

    CivilDate selected_date_{};
    CivilDate focused_date_{};
    int display_year_{2026};
    int display_month_{1};
    nuski::ui::Label* month_label_{nullptr};
    std::array<DayButton*, 42> day_buttons_{};
};

CalendarPicker& open_calendar_picker(nuski::ui::OverlayStack& overlays,
                                     nuski::ui::UiContext& ctx,
                                     nuski::gfx::RectF anchor,
                                     CivilDate initial,
                                     std::function<void(CivilDate)> on_selected);

}  // namespace todobench
