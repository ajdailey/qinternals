#pragma once

#include <cstdint>
#include <string>

namespace qi::services {

// A UTC time in FILETIME units (100 ns since 1601) in the current time zone, as
// 2026-12-18 11:20:30: the Processes tab's Start Time and the Network tab's Created. Empty for 0
// and when the conversion fails.
[[nodiscard]] std::wstring LocalTimeText(std::uint64_t utc);
// LocalTimeText in a zone with no daylight time, `bias_minutes` west of UTC (-60 is UTC+1).
[[nodiscard]] std::wstring LocalTimeText(std::uint64_t utc, std::int32_t bias_minutes);

}  // namespace qi::services
