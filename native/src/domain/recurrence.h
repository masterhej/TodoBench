// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/time_types.h"

#include <set>

namespace todobench {

enum class RecurrenceMode { FixedCalendar, AfterCompletion };
enum class RecurrenceUnit { Days, Weeks, Months, Years };

struct RecurrenceRule {
    bool enabled{false};
    RecurrenceMode mode{RecurrenceMode::FixedCalendar};
    int interval{1};
    RecurrenceUnit unit{RecurrenceUnit::Days};
    std::set<int> weekdays;
    int month_day{0};
    int month{0};
    bool reset_checklist{true};
};

ZonedDateTime next_occurrence(const RecurrenceRule& rule, const ZonedDateTime& anchor,
                              const ZonedDateTime& completion);

}  // namespace todobench
