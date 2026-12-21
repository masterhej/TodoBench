// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "domain/time_types.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace todobench {

bool is_valid_iana_timezone(std::string_view tz_id);
std::string system_iana_timezone_id();
std::vector<std::string> available_iana_timezone_ids();

#ifndef _WIN32
// POSIX implementation details shared with the in-memory TZif tests.
namespace timezone_detail {
struct Zone;
std::shared_ptr<const Zone> parse_tzif(std::string_view bytes);
InstantMs local_time_at(InstantMs instant, const std::shared_ptr<const Zone>& zone);
std::string system_zone_from_tz(const char* tz);
}  // namespace timezone_detail
#endif

}  // namespace todobench
