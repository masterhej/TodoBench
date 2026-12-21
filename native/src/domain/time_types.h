// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace todobench {

// Civil dates use the proleptic Gregorian calendar and four-digit years 0001..9999.
// Failed parses and out-of-range calculations return invalid values.
struct CivilDate {
    int year{}, month{}, day{};

    bool valid() const;
    static CivilDate parse_iso_date(std::string_view text);
    std::string format_iso_date() const;
    int iso_weekday() const;
    static int days_in_month(int year, int month);
    CivilDate add_days(int count) const;
    CivilDate add_months_clamped(int count) const;
    CivilDate add_years_clamped(int count) const;
    int days_to(CivilDate other) const;
    static CivilDate current_local_date();
    auto operator<=>(const CivilDate&) const = default;
};

struct CivilTime {
    int hour{}, minute{}, second{}, millisecond{};

    bool valid() const;
    std::string format_hm() const;
    auto operator<=>(const CivilTime&) const = default;
};

struct InstantMs {
    std::int64_t utc_ms{};
    bool valid{false};

    static InstantMs now_utc();
    static InstantMs from_utc(CivilDate date, CivilTime time);
    CivilDate utc_date() const;
    CivilTime utc_time() const;
    std::string format_iso_utc_ms() const;
    std::string format_iso_utc_sec() const;
    static InstantMs parse_iso_utc_or_offset(std::string_view text);
    InstantMs add_seconds(std::int64_t count) const;
    InstantMs add_milliseconds(std::int64_t count) const;
    InstantMs add_days(std::int64_t count) const;
    auto operator<=>(const InstantMs&) const = default;
};

struct ZonedDateTime {
    CivilDate date;
    CivilTime time;
    std::string tz_id;
    InstantMs instant;

    bool valid() const;
    static ZonedDateTime from_civil(CivilDate date, CivilTime time, std::string_view tz_id);
    static ZonedDateTime from_instant(InstantMs instant, std::string_view tz_id);
    ZonedDateTime add_days(int count) const;
    ZonedDateTime add_months(int count) const;
    ZonedDateTime add_years(int count) const;
};

inline CivilDate parse_iso_date(std::string_view text) {
    return CivilDate::parse_iso_date(text);
}
inline std::string format_iso_date(CivilDate date) {
    return date.format_iso_date();
}
inline int days_in_month(int year, int month) {
    return CivilDate::days_in_month(year, month);
}
inline CivilDate current_local_date() {
    return CivilDate::current_local_date();
}
inline InstantMs now_utc() {
    return InstantMs::now_utc();
}
inline InstantMs parse_iso_utc_or_offset(std::string_view text) {
    return InstantMs::parse_iso_utc_or_offset(text);
}
inline std::string format_iso_utc_ms(InstantMs instant) {
    return instant.format_iso_utc_ms();
}
inline std::string format_iso_utc_sec(InstantMs instant) {
    return instant.format_iso_utc_sec();
}

}  // namespace todobench
