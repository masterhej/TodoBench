// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/time_types.h"

#include "domain/timezone.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>

namespace todobench {
namespace {

using namespace std::chrono;

constexpr auto first_day = sys_days{January / 1 / 1};
constexpr auto last_day = sys_days{December / 31 / 9999};
constexpr std::int64_t first_ms = time_point_cast<milliseconds>(first_day).time_since_epoch().count();
constexpr std::int64_t end_ms = time_point_cast<milliseconds>(last_day + days{1}).time_since_epoch().count();

bool in_civil_range(InstantMs instant) {
    return instant.valid && instant.utc_ms >= first_ms && instant.utc_ms < end_ms;
}

sys_days day_point(CivilDate date) {
    return year{date.year} / unsigned(date.month) / unsigned(date.day);
}

CivilDate civil_date(sys_days point) {
    if (point < first_day || point > last_day) return {};
    const year_month_day date{point};
    return {int(date.year()), int(unsigned(date.month())), int(unsigned(date.day()))};
}

std::string padded(int value, std::size_t width = 2) {
    auto digits = std::to_string(value);
    if (digits.size() >= width) return digits;
    return std::string(width - digits.size(), '0') + digits;
}

int decimal(std::string_view digits) {
    int value = 0;
    for (const char digit : digits) {
        if (digit < '0' || digit > '9') return -1;
        value = value * 10 + (digit - '0');
    }
    return value;
}

int take_fraction(std::string_view& suffix) {
    if (!suffix.starts_with('.')) return 0;
    suffix.remove_prefix(1);
    const auto size = suffix.find_first_not_of("0123456789");
    if (size == 0 || size > 3) return -1;
    const int fraction = decimal(suffix.substr(0, size));
    suffix.remove_prefix(size);
    constexpr int scales[] = {0, 100, 10, 1};
    return fraction * scales[size];
}

std::optional<int> offset_seconds(std::string_view suffix) {
    if (suffix == "Z") return 0;
    if (suffix.size() != 6 || suffix[3] != ':') return {};
    if (suffix[0] != '+' && suffix[0] != '-') return {};
    const CivilTime offset{decimal(suffix.substr(1, 2)), decimal(suffix.substr(4, 2))};
    if (!offset.valid()) return {};
    return (suffix[0] == '-' ? -1 : 1) * (offset.hour * 3600 + offset.minute * 60);
}

std::string timestamp(InstantMs instant, bool fractional) {
    const auto date = instant.utc_date();
    if (!date.valid()) return {};
    const auto time = instant.utc_time();
    auto text = date.format_iso_date() + "T" + time.format_hm() + ":" + padded(time.second);
    if (fractional) text += "." + padded(time.millisecond, 3);
    return text + "Z";
}

InstantMs add_scaled(InstantMs instant, std::int64_t count, std::int64_t scale) {
    using Limits = std::numeric_limits<std::int64_t>;
    if (count > Limits::max() / scale || count < Limits::min() / scale) return {};
    return instant.add_milliseconds(count * scale);
}

ZonedDateTime on_date(const ZonedDateTime& value, CivilDate date) {
    if (!value.valid()) return {};
    if (value.date == date) return value;
    return ZonedDateTime::from_civil(date, value.time, value.tz_id);
}

}  // namespace

int CivilDate::days_in_month(int year, int month) {
    if (year < 1 || year > 9999 || month < 1 || month > 12) return 0;
    const auto end = std::chrono::year{year} / unsigned(month) / last;
    return int(unsigned(end.day()));
}

bool CivilDate::valid() const {
    return day >= 1 && day <= days_in_month(year, month);
}

CivilDate CivilDate::parse_iso_date(std::string_view text) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') return {};
    CivilDate date{decimal(text.substr(0, 4)), decimal(text.substr(5, 2)), decimal(text.substr(8, 2))};
    return date.valid() ? date : CivilDate{};
}

std::string CivilDate::format_iso_date() const {
    if (!valid()) return {};
    return padded(year, 4) + "-" + padded(month) + "-" + padded(day);
}

int CivilDate::iso_weekday() const {
    return valid() ? int(weekday{day_point(*this)}.iso_encoding()) : 0;
}

CivilDate CivilDate::add_days(int count) const {
    if (!valid()) return {};
    const auto point = day_point(*this);
    if (count < (first_day - point).count() || count > (last_day - point).count()) return {};
    return civil_date(point + days{count});
}

CivilDate CivilDate::add_months_clamped(int count) const {
    if (!valid()) return {};
    const auto index = (year - 1) * 12 + month - 1 + std::int64_t{count};
    if (index < 0 || index >= 9999 * 12) return {};
    const int y = int(index / 12) + 1;
    const int m = int(index % 12) + 1;
    return {y, m, std::min(day, days_in_month(y, m))};
}

CivilDate CivilDate::add_years_clamped(int count) const {
    if (count < -9999 || count > 9999) return {};
    return add_months_clamped(count * 12);
}

int CivilDate::days_to(CivilDate other) const {
    if (!valid() || !other.valid()) return 0;
    return int((day_point(other) - day_point(*this)).count());
}

CivilDate CivilDate::current_local_date() {
    return ZonedDateTime::from_instant(now_utc(), system_iana_timezone_id()).date;
}

bool CivilTime::valid() const {
    return hour >= 0 && hour < 24 && minute >= 0 && minute < 60 && second >= 0 && second < 60 && millisecond >= 0 &&
           millisecond < 1000;
}

std::string CivilTime::format_hm() const {
    if (!valid()) return {};
    return padded(hour) + ":" + padded(minute);
}

InstantMs InstantMs::now_utc() {
    return {floor<milliseconds>(system_clock::now()).time_since_epoch().count(), true};
}

InstantMs InstantMs::from_utc(CivilDate date, CivilTime time) {
    if (!date.valid() || !time.valid()) return {};
    const auto point = time_point_cast<milliseconds>(day_point(date)) + hours{time.hour} + minutes{time.minute} +
                       seconds{time.second} + milliseconds{time.millisecond};
    return {point.time_since_epoch().count(), true};
}

CivilDate InstantMs::utc_date() const {
    if (!in_civil_range(*this)) return {};
    const auto point = sys_time<milliseconds>{milliseconds{utc_ms}};
    return civil_date(floor<days>(point));
}

CivilTime InstantMs::utc_time() const {
    if (!in_civil_range(*this)) return {-1};
    constexpr auto day_ms = 86400000;
    const hh_mm_ss time{milliseconds{(utc_ms % day_ms + day_ms) % day_ms}};
    return {int(time.hours().count()), int(time.minutes().count()), int(time.seconds().count()),
            int(time.subseconds().count())};
}

std::string InstantMs::format_iso_utc_ms() const {
    return timestamp(*this, true);
}
std::string InstantMs::format_iso_utc_sec() const {
    return timestamp(*this, false);
}

InstantMs InstantMs::parse_iso_utc_or_offset(std::string_view text) {
    if (text.size() < 20 || text[10] != 'T' || text[13] != ':' || text[16] != ':') return {};
    auto suffix = text.substr(19);
    const CivilTime time{decimal(text.substr(11, 2)), decimal(text.substr(14, 2)), decimal(text.substr(17, 2)),
                         take_fraction(suffix)};
    const auto offset = offset_seconds(suffix);
    if (!offset) return {};
    const auto result = from_utc(parse_iso_date(text.substr(0, 10)), time).add_seconds(-*offset);
    return result.utc_date().valid() ? result : InstantMs{};
}

InstantMs InstantMs::add_milliseconds(std::int64_t count) const {
    using Limits = std::numeric_limits<std::int64_t>;
    if (!valid) return {};
    if (count > 0 && utc_ms > Limits::max() - count) return {};
    if (count < 0 && utc_ms < Limits::min() - count) return {};
    return {utc_ms + count, true};
}

InstantMs InstantMs::add_seconds(std::int64_t count) const {
    return add_scaled(*this, count, 1000);
}

InstantMs InstantMs::add_days(std::int64_t count) const {
    return add_scaled(*this, count, 86400000);
}

bool ZonedDateTime::valid() const {
    return instant.valid && date.valid() && time.valid() && !tz_id.empty();
}

ZonedDateTime ZonedDateTime::add_days(int count) const {
    return on_date(*this, date.add_days(count));
}

ZonedDateTime ZonedDateTime::add_months(int count) const {
    return on_date(*this, date.add_months_clamped(count));
}

ZonedDateTime ZonedDateTime::add_years(int count) const {
    return on_date(*this, date.add_years_clamped(count));
}

}  // namespace todobench
