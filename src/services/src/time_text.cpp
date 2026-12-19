#include "qi/services/time_text.h"

#include <cstdint>
#include <format>
#include <string>

#include "qi/native/system_info.h"

namespace qi::services {
namespace {

// `time` as 2026-12-18 11:20:30; empty when the conversion failed (every field zero).
[[nodiscard]] std::wstring Text(const native::LocalTime& time) {
  if (time.year == 0) {
    return {};
  }
  return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}", time.year, time.month, time.day,
                     time.hour, time.minute, time.second);
}

}  // namespace

std::wstring LocalTimeText(std::uint64_t utc) {
  return utc == 0 ? std::wstring() : Text(native::LocalTimeAt(utc));
}

std::wstring LocalTimeText(std::uint64_t utc, std::int32_t bias_minutes) {
  return utc == 0 ? std::wstring()
                  : Text(native::LocalTimeAt(utc, native::FixedZone{bias_minutes}));
}

}  // namespace qi::services
