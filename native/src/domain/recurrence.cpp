// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/recurrence.h"

#include <algorithm>
#include <limits>

namespace todobench {
namespace {

ZonedDateTime add_units(const ZonedDateTime& value, RecurrenceUnit unit, int interval) {
    switch (unit) {
    case RecurrenceUnit::Days: return value.add_days(interval);
    case RecurrenceUnit::Weeks:
        if (interval > std::numeric_limits<int>::max() / 7) return {};
        return value.add_days(interval * 7);
    case RecurrenceUnit::Months: return value.add_months(interval);
    case RecurrenceUnit::Years: return value.add_years(interval);
    }
    return value;
}

CivilDate clamped_date(int year, int month, int day) {
    const auto valid_month = std::clamp(month, 1, 12);
    const auto last_day = CivilDate::days_in_month(year, valid_month);
    if (last_day <= 0) return {};
    return {year, valid_month, std::clamp(day, 1, last_day)};
}

ZonedDateTime fixed_next_weekly(const RecurrenceRule& rule, const ZonedDateTime& anchor) {
    const auto anchor_week = anchor.date.add_days(1 - anchor.date.iso_weekday());
    auto candidate = anchor.date.add_days(1);
    for (int guard = 0; guard < 3660 && candidate.valid(); ++guard) {
        const auto week = anchor_week.days_to(candidate) / 7;
        const auto selected_week = week % rule.interval == 0;
        const auto selected_day = rule.weekdays.contains(candidate.iso_weekday());
        if (selected_week && selected_day) {
            return ZonedDateTime::from_civil(candidate, anchor.time, anchor.tz_id);
        }
        candidate = candidate.add_days(1);
    }
    return {};
}

ZonedDateTime fixed_next(const RecurrenceRule& rule, const ZonedDateTime& anchor) {
    if (rule.unit == RecurrenceUnit::Weeks && !rule.weekdays.empty()) {
        return fixed_next_weekly(rule, anchor);
    }
    if (rule.unit == RecurrenceUnit::Months && rule.month_day > 0) {
        const auto next = anchor.date.add_months_clamped(rule.interval);
        if (!next.valid()) return {};
        return ZonedDateTime::from_civil(clamped_date(next.year, next.month, rule.month_day),
                                         anchor.time, anchor.tz_id);
    }
    if (rule.unit == RecurrenceUnit::Years && rule.month > 0 && rule.month_day > 0) {
        if (rule.interval > 9999 - anchor.date.year) return {};
        const auto year = anchor.date.year + rule.interval;
        return ZonedDateTime::from_civil(clamped_date(year, rule.month, rule.month_day),
                                         anchor.time, anchor.tz_id);
    }
    return add_units(anchor, rule.unit, rule.interval);
}

ZonedDateTime skip_missed_fixed(const RecurrenceRule& rule, ZonedDateTime candidate,
                                const ZonedDateTime& completion) {
    if (!candidate.valid()) return {};
    const auto horizon = completion.valid() ? completion : candidate;
    int guard = 0;
    while (candidate.valid() && candidate.date <= horizon.date && guard < 4096) {
        candidate = fixed_next(rule, candidate);
        ++guard;
    }
    return candidate;
}

}  // namespace

ZonedDateTime next_occurrence(const RecurrenceRule& rule, const ZonedDateTime& anchor,
                              const ZonedDateTime& completion) {
    if (!rule.enabled || rule.interval < 1) return {};
    if (rule.mode == RecurrenceMode::AfterCompletion) {
        const auto base = completion.valid() ? completion : anchor;
        return base.valid() ? add_units(base, rule.unit, rule.interval) : ZonedDateTime{};
    }
    if (!anchor.valid()) return {};
    const auto candidate = fixed_next(rule, anchor);
    if (!completion.valid()) return candidate;
    return skip_missed_fixed(rule, candidate, completion);
}

}  // namespace todobench
