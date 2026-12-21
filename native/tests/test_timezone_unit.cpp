// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/timezone.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <source_location>

namespace {

using namespace todobench;

void verify(bool passed, std::source_location where = std::source_location::current()) {
    if (passed) return;
    std::fprintf(stderr, "%s:%u: check failed in %s\n", where.file_name(), unsigned(where.line()),
                 where.function_name());
    std::abort();
}

void test_dates() {
    for (const auto text :
         {"", "0000-01-01", "1900-02-29", "2024-04-31", "2024-00-01", "2024-01-00", "2024-13-01", "2024-1-01",
          "2024-01-011", "2024/01/01", "2024-0a-01", "2024-02-29 ", " 024-01-01", "2024-01-01T00:00:00Z"}) {
        verify(!parse_iso_date(text).valid());
    }
    const auto leap = parse_iso_date("2024-02-29");
    verify(leap == CivilDate{2024, 2, 29});
    verify(days_in_month(2000, 2) == 29);
    verify(days_in_month(2100, 2) == 28);
    verify(days_in_month(2024, 13) == 0);
    verify(leap.add_years_clamped(1).format_iso_date() == "2025-02-28");
    verify(parse_iso_date("2024-01-31").add_months_clamped(1) == leap);
    verify(parse_iso_date("2023-03-31").add_months_clamped(-1).format_iso_date() == "2023-02-28");
    verify(leap.add_days(1).format_iso_date() == "2024-03-01");
    verify(leap.days_to(leap.add_days(-400)) == -400);
    const auto monday = parse_iso_date("2024-01-01");
    for (int i = 0; i < 7; ++i)
        verify(monday.add_days(i).iso_weekday() == i + 1);
    verify(!parse_iso_date("0001-01-01").add_days(-1).valid());
    verify(!parse_iso_date("9999-12-31").add_months_clamped(1).valid());
    verify(!leap.add_days(std::numeric_limits<int>::max()).valid());
    verify(current_local_date().valid());
}

void test_times() {
    verify(CivilTime{7, 5, 59, 999}.format_hm() == "07:05");
    verify(CivilTime{7, 5} < CivilTime{7, 5, 0, 1});
    verify(!CivilTime{24, 0}.valid());
    verify(!CivilTime{0, 60}.valid());
    verify(!CivilTime{0, 0, 60}.valid());
    verify(!CivilTime{0, 0, 0, 1000}.valid());
    verify(now_utc().valid);
    const auto epoch = parse_iso_utc_or_offset("1970-01-01T00:00:00Z");
    verify(epoch.valid && epoch.utc_ms == 0);
    verify(epoch.format_iso_utc_ms() == "1970-01-01T00:00:00.000Z");
    verify(epoch.add_milliseconds(-1).format_iso_utc_ms() == "1969-12-31T23:59:59.999Z");
    verify(epoch.add_seconds(1).format_iso_utc_sec() == "1970-01-01T00:00:01Z");
    verify(epoch.add_days(1).utc_ms == 86400000);
    verify(parse_iso_utc_or_offset("1970-01-01T02:00:00+02:00") == epoch);
    verify(parse_iso_utc_or_offset("1969-12-31T19:00:00.123-05:00") == epoch.add_milliseconds(123));
    verify(parse_iso_utc_or_offset("1970-01-01T05:30:00.5+05:30") == epoch.add_milliseconds(500));
    verify(!epoch.add_days(std::numeric_limits<std::int64_t>::max()).valid);
    verify(!InstantMs{}.add_seconds(0).valid);
}

void test_invalid_stamps() {
    for (const auto text : {"2024-03-10T12:00:00", "2024-03-10T12:00:00.Z", "2024-03-10T12:00:00Z!",
                            "2024-02-30T00:00:00Z", "2024-03-10T24:00:00Z", "2024-03-10T12:00:00+24:00",
                            "2024-03-10T12:00:00-05:60", "2024-03-10T12:00:00+0200"}) {
        verify(!parse_iso_utc_or_offset(text).valid);
    }
}

void test_instant_bounds() {
    const auto first = InstantMs::from_utc({1, 1, 1}, {});
    const auto last = InstantMs::from_utc({9999, 12, 31}, {23, 59, 59, 999});
    verify(first.format_iso_utc_ms() == "0001-01-01T00:00:00.000Z");
    verify(last.format_iso_utc_ms() == "9999-12-31T23:59:59.999Z");
    using Limits = std::numeric_limits<std::int64_t>;
    for (const auto instant : {first.add_milliseconds(-1), last.add_milliseconds(1), InstantMs{Limits::min(), true},
                               InstantMs{Limits::max(), true}}) {
        verify(!instant.utc_date().valid());
        verify(!instant.utc_time().valid());
        verify(instant.format_iso_utc_ms().empty());
    }
}

void test_zones() {
    const auto ids = available_iana_timezone_ids();
    verify(std::is_sorted(ids.begin(), ids.end()));
    verify(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
    verify(available_iana_timezone_ids() == ids);
    verify(is_valid_iana_timezone(system_iana_timezone_id()));
    for (const auto id : {"UTC", "America/New_York", "Europe/Berlin"}) {
        verify(is_valid_iana_timezone(id));
        verify(std::binary_search(ids.begin(), ids.end(), std::string(id)));
    }
    for (const auto id : {"", "No/Such_Zone", "America//New_York", "../UTC", "/UTC", "zone.tab", "right/UTC",
                          "posix/UTC", "localtime", "posixrules"}) {
        verify(!std::binary_search(ids.begin(), ids.end(), std::string(id)));
        verify(!is_valid_iana_timezone(id));
        verify(!ZonedDateTime::from_civil({2024, 1, 1}, {}, id).valid());
    }
    const auto utc = ZonedDateTime::from_civil({2024, 2, 29}, {23, 59, 58, 123}, "UTC");
    verify(utc.instant.format_iso_utc_ms() == "2024-02-29T23:59:58.123Z");
    verify(utc.add_years(1).instant.format_iso_utc_sec() == "2025-02-28T23:59:58Z");
    verify(!ZonedDateTime::from_instant({}, "UTC").valid());
    verify(!ZonedDateTime::from_civil({2024, 2, 30}, {}, "UTC").valid());
}

void check_local(std::string_view id, CivilDate date, CivilTime requested, CivilTime actual,
                 std::string_view expected_utc) {
    const auto zoned = ZonedDateTime::from_civil(date, requested, id);
    verify(zoned.valid());
    verify(zoned.date == date && zoned.time == actual && zoned.tz_id == id);
    verify(zoned.instant.format_iso_utc_ms() == expected_utc);
    const auto back = ZonedDateTime::from_instant(zoned.instant, id);
    verify(back.date == date && back.time == actual);
}

void test_transitions() {
    constexpr auto ny = "America/New_York";
    check_local(ny, {2024, 3, 10}, {2, 30}, {3, 30}, "2024-03-10T07:30:00.000Z");
    check_local(ny, {2024, 3, 10}, {2, 30, 5, 7}, {3, 30, 5, 7}, "2024-03-10T07:30:05.007Z");
    check_local(ny, {2024, 11, 3}, {1, 30}, {1, 30}, "2024-11-03T05:30:00.000Z");
    const auto later = ZonedDateTime::from_instant(parse_iso_utc_or_offset("2024-11-03T06:30:00Z"), ny);
    verify(later.time == CivilTime{1, 30});
    verify(later.add_days(0).instant == later.instant);
    constexpr auto berlin = "Europe/Berlin";
    check_local(berlin, {2024, 3, 31}, {2, 30}, {3, 30}, "2024-03-31T01:30:00.000Z");
    check_local(berlin, {2024, 10, 27}, {2, 30}, {2, 30}, "2024-10-27T00:30:00.000Z");
    check_local(ny, {2050, 3, 13}, {2, 30}, {3, 30}, "2050-03-13T07:30:00.000Z");
    check_local(ny, {2050, 11, 6}, {1, 30}, {1, 30}, "2050-11-06T05:30:00.000Z");
    check_local(berlin, {2050, 3, 27}, {2, 30}, {3, 30}, "2050-03-27T01:30:00.000Z");
    check_local("Australia/Lord_Howe", {2050, 10, 2}, {2, 15}, {2, 45}, "2050-10-01T15:45:00.000Z");
    check_local("Europe/Dublin", {2050, 1, 1}, {12}, {12}, "2050-01-01T12:00:00.000Z");
    check_local("Europe/Dublin", {2050, 7, 1}, {12}, {12}, "2050-07-01T11:00:00.000Z");
}

void test_transition_boundaries() {
    constexpr auto ny = "America/New_York";
    const auto spring = parse_iso_utc_or_offset("2024-03-10T07:00:00Z");
    const auto fall = parse_iso_utc_or_offset("2024-11-03T06:00:00Z");
    for (const auto change : {spring, fall}) {
        const auto before = ZonedDateTime::from_instant(change.add_milliseconds(-1), ny);
        verify(before.time == CivilTime{1, 59, 59, 999});
        const auto at = ZonedDateTime::from_instant(before.instant.add_milliseconds(1), ny);
        verify(at.time == (change == spring ? CivilTime{3} : CivilTime{1}));
    }
    const auto gap = ZonedDateTime::from_civil({2024, 3, 9}, {2}, ny).add_days(1);
    verify(gap.time == CivilTime{3} && gap.instant == spring);
    const auto fold = ZonedDateTime::from_civil({2024, 11, 4}, {1}, ny).add_days(-1);
    verify(fold.time == CivilTime{1} && fold.instant == fall.add_seconds(-3600));
    check_local(ny, {2024, 3, 10}, {2, 59, 59, 999}, {3, 59, 59, 999}, "2024-03-10T07:59:59.999Z");
    check_local(ny, {2024, 11, 3}, {1, 59, 59, 999}, {1, 59, 59, 999}, "2024-11-03T05:59:59.999Z");
    check_local(ny, {2024, 11, 3}, {2}, {2}, "2024-11-03T07:00:00.000Z");
}

#ifndef _WIN32
std::string tzif_block(int width) {
    // A single transition at the epoch with a zero offset distinguishes table and footer results.
    std::string block(44, '\0');
    block.replace(0, 5, "TZif3");
    block[35] = 1;  // timecnt
    block[39] = 1;  // typecnt
    block[43] = 4;  // charcnt
    block.append(width + 1 + 6, '\0');  // transition, type index, local time type
    block.append("UTC", 4);
    return block;
}

auto footer_zone(const std::string& rule) {
    auto zone = timezone_detail::parse_tzif(tzif_block(4) + tzif_block(8) + "\n" + rule + "\n");
    verify(bool(zone));
    return zone;
}

void test_permanent_dst() {
    const auto zone = footer_zone("EST5EDT,0/0,J365/25");
    const InstantMs epoch{0, true};
    verify(timezone_detail::local_time_at(epoch.add_milliseconds(-1), zone) == epoch.add_milliseconds(-1));
    verify(timezone_detail::local_time_at(epoch, zone) == epoch.add_seconds(-14400));
    const auto start = InstantMs::from_utc({2040, 1, 1}, {5});
    for (int day = -1; day <= 366; ++day) {
        const auto point = start.add_days(day);
        verify(timezone_detail::local_time_at(point, zone) == point.add_seconds(-14400));
    }
}

void test_footer_rules() {
    const auto julian = footer_zone("STD0DST,J60/0,J300/0");
    const auto numbered = footer_zone("STD0DST,59/0,299/0");
    const auto leap = InstantMs::from_utc({2040, 2, 29}, {});
    verify(timezone_detail::local_time_at(leap, julian) == leap);
    verify(timezone_detail::local_time_at(leap, numbered) == leap.add_seconds(3600));
    for (const auto march : {leap.add_days(1), InstantMs::from_utc({2041, 3, 1}, {})}) {
        verify(timezone_detail::local_time_at(march, julian) == march.add_seconds(3600));
        verify(timezone_detail::local_time_at(march, numbered) == march.add_seconds(3600));
    }
    // Irish winter time has a negative daylight adjustment.
    const auto irish = footer_zone("IST-1GMT0,M10.5.0,M3.5.0/1");
    const auto winter = InstantMs::from_utc({2050, 1, 1}, {});
    const auto summer = InstantMs::from_utc({2050, 7, 1}, {});
    verify(timezone_detail::local_time_at(winter, irish) == winter);
    verify(timezone_detail::local_time_at(summer, irish) == summer.add_seconds(3600));
}

void test_tz_environment() {
    using timezone_detail::system_zone_from_tz;
    verify(system_zone_from_tz("America/New_York") == "America/New_York");
    verify(system_zone_from_tz(":Europe/Berlin") == "Europe/Berlin");
    for (const auto tz : {"", ":", "Invalid/Zone", ":../UTC", ":/outside/zoneinfo"}) {
        verify(system_zone_from_tz(tz) == "UTC");
    }
    verify(is_valid_iana_timezone(system_zone_from_tz(nullptr)));
}
#endif

void test_calendar_arithmetic() {
    const auto before = ZonedDateTime::from_civil({2024, 3, 9}, {12, 15}, "America/New_York");
    const auto after = before.add_days(1);
    verify(after.time == before.time && after.instant == before.instant.add_seconds(23 * 3600));
    verify(before.add_months(1).instant.format_iso_utc_sec() == "2024-04-09T16:15:00Z");
    verify(before.add_years(1).instant.format_iso_utc_sec() == "2025-03-09T16:15:00Z");
    const auto fall = ZonedDateTime::from_civil({2024, 10, 26}, {12, 0}, "Europe/Berlin");
    verify(fall.add_days(1).instant == fall.instant.add_seconds(25 * 3600));
}

}  // namespace

int main() {
    test_dates();
    test_times();
    test_invalid_stamps();
    test_instant_bounds();
    test_zones();
    test_transitions();
    test_transition_boundaries();
    test_calendar_arithmetic();
#ifndef _WIN32
    test_permanent_dst();
    test_footer_rules();
    test_tz_environment();
#endif
}
