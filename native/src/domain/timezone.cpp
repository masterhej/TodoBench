// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/timezone.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <optional>

namespace todobench {
namespace {

using namespace std::chrono;

bool ascii_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool name_character(char c) {
    return ascii_letter(c) || (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '_';
}

bool zone_name(std::string_view id) {
    if (id.empty() || id.size() > 255 || id.front() == '/' || id.back() == '/') return false;
    if (id.starts_with("posix/") || id.starts_with("right/") || id.find("//") != id.npos) return false;
    if (id == "localtime" || id == "posixrules") return false;
    return std::all_of(id.begin(), id.end(), [](char c) { return c == '/' || name_character(c); });
}

#ifdef _WIN32

const time_zone* find_zone(std::string_view id) {
    if (!zone_name(id)) return nullptr;
    try {
        return locate_zone(id);
    } catch (const std::exception&) {
        return nullptr;
    }
}

InstantMs local_time_at(InstantMs instant, std::string_view id) {
    const auto* zone = find_zone(id);
    if (!zone) return {};
    try {
        const auto info = zone->get_info(sys_time<milliseconds>{milliseconds{instant.utc_ms}});
        return instant.add_seconds(info.offset.count());
    } catch (const std::exception&) {
        return {};
    }
}

InstantMs resolve_local(InstantMs wall, std::string_view id) {
    const auto* zone = find_zone(id);
    if (!zone) return {};
    try {
        const auto info = zone->get_info(local_time<milliseconds>{milliseconds{wall.utc_ms}});
        // The pre-transition offset gives the first occurrence or advances through a gap.
        return wall.add_seconds(-info.first.offset.count());
    } catch (const std::exception&) {
        return {};
    }
}

#else

namespace fs = std::filesystem;

struct InvalidZone {};

void require(bool condition) {
    if (!condition) throw InvalidZone{};
}

// A POSIX transition is expressed in local time immediately before the change.
struct Rule {
    enum class Kind { Julian, ZeroBased, MonthWeekDay };
    Kind kind{};
    int number{};
    int week{};
    int weekday_index{};
    int at{7200};

    sys_days date(year y) const {
        if (kind == Kind::MonthWeekDay) {
            const auto m = y / unsigned(number);
            const auto first = sys_days{m / 1};
            const auto delta = weekday{unsigned(weekday_index)} - weekday{first};
            const auto candidate = first + delta + weeks{week - 1};
            return candidate > sys_days{m / last} ? candidate - weeks{1} : candidate;
        }
        const auto jan = sys_days{y / January / 1};
        if (kind == Kind::ZeroBased) return jan + days{number};
        const bool skip_leap_day = y.is_leap() && number >= 60;
        return jan + days{number - 1 + int(skip_leap_day)};
    }

    sys_seconds latest(sys_seconds point, int offset) const {
        const auto y = year_month_day{floor<days>(point)}.year();
        // Signed transition hours can move an event into an adjacent year.
        for (int i = 1; i >= -2; --i) {
            const auto event = date(y + years{i}) + seconds{at - offset};
            if (event <= point) return event;
        }
        throw InvalidZone{};
    }
};

struct Footer {
    int standard{};
    int daylight{};
    Rule start;
    Rule end;

    int offset_at(sys_seconds point) const {
        if (standard == daylight) return standard;
        // In a permanent-DST footer, each year's end coincides with the next start.
        return start.latest(point, standard) >= end.latest(point, daylight) ? daylight : standard;
    }
};

class FooterReader {
public:
    explicit FooterReader(std::string_view text) : text_(text) {}

    Footer parse() {
        Footer result;
        name();
        // POSIX signs describe what to add to local time to get UTC.
        result.standard = -clock_value(24);
        result.daylight = result.standard;
        if (text_.empty()) return result;
        name();
        result.daylight = text_.starts_with(',') ? result.standard + 3600 : -clock_value(24);
        require(take(','));
        result.start = rule();
        require(take(','));
        result.end = rule();
        require(text_.empty());
        return result;
    }

private:
    std::string_view text_;

    bool take(char c) {
        if (!text_.starts_with(c)) return false;
        text_.remove_prefix(1);
        return true;
    }

    void name() {
        const bool quoted = take('<');
        const auto size = text_.size();
        while (!text_.empty() && (quoted ? name_character(text_.front()) : ascii_letter(text_.front()))) {
            text_.remove_prefix(1);
        }
        require(size - text_.size() >= 3);
        if (quoted) require(take('>'));
    }

    int number(int low, int high) {
        int value = 0;
        const auto size = text_.size();
        while (!text_.empty() && text_.front() >= '0' && text_.front() <= '9') {
            value = value * 10 + text_.front() - '0';
            require(value <= high);
            text_.remove_prefix(1);
        }
        require(text_.size() < size && value >= low);
        return value;
    }

    int clock_value(int maximum_hour) {
        const bool negative = take('-');
        if (!negative) take('+');
        int value = number(0, maximum_hour) * 3600;
        if (take(':')) {
            value += number(0, 59) * 60;
            if (take(':')) value += number(0, 59);
        }
        return negative ? -value : value;
    }

    Rule rule() {
        Rule result;
        if (take('M')) {
            result.kind = Rule::Kind::MonthWeekDay;
            result.number = number(1, 12);
            require(take('.'));
            result.week = number(1, 5);
            require(take('.'));
            result.weekday_index = number(0, 6);
        } else if (take('J')) {
            result.number = number(1, 365);
        } else {
            result.kind = Rule::Kind::ZeroBased;
            result.number = number(0, 365);
        }
        if (take('/')) result.at = clock_value(167);
        return result;
    }
};

struct Transition {
    std::int64_t second;
    int offset;
};

}  // namespace

namespace timezone_detail {

struct Zone {
    int initial{};
    std::vector<Transition> transitions;
    std::vector<int> offsets;
    std::optional<Footer> footer;

    int offset_at(InstantMs instant) const {
        const auto point = floor<seconds>(sys_time<milliseconds>{milliseconds{instant.utc_ms}});
        const auto epoch = point.time_since_epoch().count();
        if (footer && (transitions.empty() || epoch >= transitions.back().second)) {
            return footer->offset_at(point);
        }
        const auto next = std::upper_bound(transitions.begin(), transitions.end(), epoch,
                                           [](std::int64_t value, const Transition& t) { return value < t.second; });
        return next == transitions.begin() ? initial : std::prev(next)->offset;
    }

    InstantMs resolve(InstantMs wall) const {
        InstantMs gap;
        // Descending offsets give ascending UTC candidates, including both sides of a fold.
        for (const int offset : offsets) {
            const auto candidate = wall.add_seconds(-offset);
            const int actual = offset_at(candidate);
            if (actual == offset) return candidate;
            // Confirm both sides of a gap so unrelated historical offsets cannot match.
            if (actual > offset && offset_at(wall.add_seconds(-actual)) == offset) gap = candidate;
        }
        return gap;
    }
};

InstantMs local_time_at(InstantMs instant, const std::shared_ptr<const Zone>& zone) {
    if (!zone) return {};
    return instant.add_seconds(zone->offset_at(instant));
}

}  // namespace timezone_detail

namespace {

using timezone_detail::Zone;

struct Counts {
    std::uint64_t universal, standard, leaps, times, types, chars;

    std::uint64_t size(unsigned width) const {
        return times * (width + 1) + types * 6 + chars + leaps * (width + 4) + standard + universal;
    }
};

class TzifReader {
public:
    explicit TzifReader(std::string_view bytes) : bytes_(bytes) {}

    Zone parse() {
        const auto version = header();
        auto counts = read_counts();
        if (version != '\0') {
            take(counts.size(4));
            require(header() == version);
            counts = read_counts();
        }
        auto zone = block(counts, version == '\0' ? 4 : 8);
        if (version != '\0') read_footer(zone);
        require(bytes_.empty());
        auto& offsets = zone.offsets;
        std::sort(offsets.rbegin(), offsets.rend());
        offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
        return zone;
    }

private:
    std::string_view bytes_;

    std::string_view take(std::uint64_t size) {
        require(size <= bytes_.size());
        const auto result = bytes_.substr(0, size);
        bytes_.remove_prefix(size);
        return result;
    }

    std::uint64_t integer(unsigned width) {
        std::uint64_t value = 0;
        for (unsigned char byte : take(width))
            value = (value << 8) | byte;
        return value;
    }

    char header() {
        require(take(4) == "TZif");
        const char version = take(16).front();
        require(version == '\0' || version == '2' || version == '3' || version == '4');
        return version;
    }

    Counts read_counts() {
        Counts counts{integer(4), integer(4), integer(4), integer(4), integer(4), integer(4)};
        require(counts.types > 0 && counts.types <= 256 && counts.chars > 0);
        require(counts.standard == 0 || counts.standard == counts.types);
        require(counts.universal == 0 || counts.universal == counts.types);
        return counts;
    }

    Zone block(const Counts& counts, unsigned width) {
        require(counts.size(width) <= bytes_.size());
        Zone zone;
        for (std::uint64_t i = 0; i < counts.times; ++i) {
            const auto raw = integer(width);
            const auto second = width == 8 ? std::int64_t(raw) : std::int32_t(raw);
            require(zone.transitions.empty() || second > zone.transitions.back().second);
            zone.transitions.push_back({second, 0});
        }
        const auto indices = take(counts.times);
        for (std::uint64_t i = 0; i < counts.types; ++i) {
            const auto offset = std::int32_t(integer(4));
            require(offset >= -89999 && offset <= 93599);
            require(integer(1) <= 1 && integer(1) < counts.chars);
            zone.offsets.push_back(offset);
        }
        zone.initial = zone.offsets.front();
        for (std::size_t i = 0; i < indices.size(); ++i) {
            const auto index = static_cast<unsigned char>(indices[i]);
            require(index < zone.offsets.size());
            zone.transitions[i].offset = zone.offsets[index];
        }
        require(take(counts.chars).back() == '\0');
        take(counts.leaps * (width + 4) + counts.standard + counts.universal);
        return zone;
    }

    void read_footer(Zone& zone) {
        require(bytes_.size() >= 2 && bytes_.front() == '\n' && bytes_.back() == '\n');
        const auto text = bytes_.substr(1, bytes_.size() - 2);
        if (!text.empty()) {
            zone.footer = FooterReader{text}.parse();
            zone.offsets.push_back(zone.footer->standard);
            zone.offsets.push_back(zone.footer->daylight);
        }
        bytes_ = {};
    }
};

}  // namespace

std::shared_ptr<const timezone_detail::Zone> timezone_detail::parse_tzif(std::string_view bytes) {
    try {
        return std::make_shared<Zone>(TzifReader{bytes}.parse());
    } catch (const InvalidZone&) {
        return {};
    }
}

namespace {

fs::path zone_root() {
    const char* configured = std::getenv("TZDIR");
    if (configured && *configured) return configured;
    std::error_code error;
    if (fs::is_directory("/usr/share/zoneinfo", error)) return "/usr/share/zoneinfo";
    return "/var/db/timezone/zoneinfo";
}

std::string relative_zone(const fs::path& path, const fs::path& root) {
    std::error_code error;
    const auto relative = fs::relative(path, root, error).generic_string();
    if (error || !zone_name(relative)) return {};
    return relative;
}

bool has_tzif_header(const fs::directory_entry& entry, const fs::path& root) {
    std::error_code error;
    if (!entry.is_regular_file(error)) return false;
    if (entry.is_symlink(error) && relative_zone(entry.path(), root).empty()) return false;
    if (error) return false;
    std::ifstream input(entry.path(), std::ios::binary);
    char magic[4];
    return input.read(magic, sizeof magic) && std::string_view(magic, sizeof magic) == "TZif";
}

bool collect_zone_ids(const fs::path& root, std::vector<std::string>& ids) {
    std::error_code error;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error);
    for (; !error && it != fs::recursive_directory_iterator{}; it.increment(error)) {
        const auto id = it->path().lexically_relative(root).generic_string();
        if (id == "posix" || id == "right") it.disable_recursion_pending();
        if (zone_name(id) && has_tzif_header(*it, root)) ids.push_back(id);
    }
    return !error;
}

std::shared_ptr<const Zone> read_zone(const fs::path& root, std::string_view id) {
    std::error_code error;
    const auto path = root / id;
    if (relative_zone(path, root).empty() || !fs::is_regular_file(path, error)) return {};
    const auto size = fs::file_size(path, error);
    if (error || size < 44 || size > 1024 * 1024) return {};
    std::ifstream input(path, std::ios::binary);
    std::string bytes(size, '\0');
    if (!input.read(bytes.data(), std::streamsize(size))) return {};
    return timezone_detail::parse_tzif(bytes);
}

std::shared_ptr<const Zone> find_zone(std::string_view id) {
    if (!zone_name(id)) return {};
    struct Entry {
        fs::path root;
        std::string id;
        std::shared_ptr<const Zone> zone;
    };
    static std::mutex mutex;
    static std::list<Entry> cache;
    constexpr std::size_t capacity = 64;
    const auto root = zone_root();
    const std::lock_guard lock(mutex);
    const auto found = std::find_if(cache.begin(), cache.end(),
                                    [&](const Entry& entry) { return entry.id == id && entry.root == root; });
    if (found != cache.end()) {
        cache.splice(cache.begin(), cache, found);
        return found->zone;
    }
    auto zone = read_zone(root, id);
    if (zone) {
        cache.push_front({root, std::string(id), zone});
        if (cache.size() > capacity) cache.pop_back();
    }
    return zone;
}

InstantMs local_time_at(InstantMs instant, std::string_view id) {
    return timezone_detail::local_time_at(instant, find_zone(id));
}

InstantMs resolve_local(InstantMs wall, std::string_view id) {
    const auto zone = find_zone(id);
    if (!zone) return {};
    return zone->resolve(wall);
}

std::string local_zone_id(const char* tz) {
    if (tz) {
        std::string_view id{tz};
        if (id.starts_with(':')) id.remove_prefix(1);
        if (id.starts_with('/')) return relative_zone(id, zone_root());
        return std::string(id);
    }
    std::error_code error;
    if (!fs::is_symlink("/etc/localtime", error)) return {};
    return relative_zone("/etc/localtime", zone_root());
}

#endif

}  // namespace

bool is_valid_iana_timezone(std::string_view tz_id) {
    return tz_id == "UTC" || bool(find_zone(tz_id));
}

#ifndef _WIN32
std::string timezone_detail::system_zone_from_tz(const char* tz) {
    auto id = local_zone_id(tz);
    return is_valid_iana_timezone(id) ? id : "UTC";
}
#endif

std::string system_iana_timezone_id() {
#ifdef _WIN32
    try {
        const auto* zone = current_zone();
        return zone && zone_name(zone->name()) ? std::string(zone->name()) : "UTC";
    } catch (const std::exception&) {
        return "UTC";
    }
#else
    return timezone_detail::system_zone_from_tz(std::getenv("TZ"));
#endif
}

std::vector<std::string> available_iana_timezone_ids() {
    std::vector<std::string> ids{"UTC"};
#ifdef _WIN32
    try {
        const auto& db = get_tzdb();
        for (const auto& zone : db.zones)
            if (zone_name(zone.name())) ids.emplace_back(zone.name());
        for (const auto& link : db.links)
            if (zone_name(link.name())) ids.emplace_back(link.name());
    } catch (const std::exception&) {
        return {"UTC"};
    }
#else
    static std::mutex mutex;
    static fs::path cached_root;
    static std::vector<std::string> cached_ids;
    const auto root = zone_root();
    const std::lock_guard lock(mutex);
    if (root == cached_root) return cached_ids;
    const bool complete = collect_zone_ids(root, ids);
#endif
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
#ifndef _WIN32
    if (complete) {
        cached_ids = ids;
        cached_root = root;
    }
#endif
    return ids;
}

ZonedDateTime ZonedDateTime::from_instant(InstantMs instant, std::string_view tz_id) {
    if (!instant.utc_date().valid()) return {};
    const auto local = tz_id == "UTC" ? instant : local_time_at(instant, tz_id);
    const auto date = local.utc_date();
    if (!date.valid()) return {};
    return {date, local.utc_time(), std::string(tz_id), instant};
}

ZonedDateTime ZonedDateTime::from_civil(CivilDate date, CivilTime time, std::string_view tz_id) {
    const auto wall = InstantMs::from_utc(date, time);
    if (!wall.valid) return {};
    const auto instant = tz_id == "UTC" ? wall : resolve_local(wall, tz_id);
    return from_instant(instant, tz_id);
}

}  // namespace todobench
