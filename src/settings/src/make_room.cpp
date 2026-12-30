#include "make_room.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/native/text.h"
#include "qi/settings/settings.h"

namespace qi::settings::detail {
namespace {

// The bytes of a line, "=" and its end included.
[[nodiscard]] std::size_t LineBytes(const SettingsValues::value_type& entry) {
  const Result<std::string> value = native::Utf16ToUtf8(entry.second);
  return entry.first.size() + (value ? value->size() : 0) + 2;
}

}  // namespace

SettingsValues MakeRoom(SettingsValues values) {
  constexpr std::size_t kVersionLine = std::string_view("version=1\n").size();
  std::size_t bytes = kVersionLine;
  for (const auto& entry : values) {
    bytes += LineBytes(entry);
  }
  // The keys that are not read, then those with a value this version does not write.
  for (const bool read : {false, true}) {
    for (auto it = values.end(); it != values.begin();) {
      if (values.size() <= kMostSettingsKeys && bytes <= kSettingsFileCap) {
        return values;
      }
      --it;
      const std::optional<std::size_t> longest = LongestValueOf(it->first);
      if (read ? longest && it->second.size() > *longest : !longest) {
        bytes -= LineBytes(*it);
        if (read && it->first.starts_with(kProcessesColumnSetsKey)) {
          // Settings::List ends at the first number without a key.
          it->second.clear();
          bytes += LineBytes(*it);
        } else {
          it = values.erase(it);
        }
      }
    }
  }
  return values;
}

}  // namespace qi::settings::detail
