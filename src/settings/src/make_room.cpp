#include "make_room.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

#include "qi/native/text.h"
#include "qi/settings/settings.h"

namespace qi::settings::detail {
namespace {

enum class Group : std::uint8_t { kUnread, kFamily, kRead };

[[nodiscard]] Group GroupOf(std::wstring_view key) noexcept {
  constexpr std::array kRead{kLogFileKey,
                             kThemeKey,
                             kSymbolServerKey,
                             kSymbolCacheKey,
                             kSignaturesVerifyKey,
                             kSignaturesOnlineKey,
                             kProcessesOrderKey,
                             kProcessesPseudoRowsKey,
                             kProcessesColumnsKey,
                             kProcessesHeatmapKey,
                             kProcessesIntervalKey,
                             kProcessesLowerPaneKey,
                             kProcessesLowerViewKey,
                             kNetworkResolveKey,
                             kNetworkColumnsKey,
                             kNetworkOrderKey};
  if (std::ranges::contains(kRead, key)) {
    return Group::kRead;
  }
  const auto in = [key](std::wstring_view family) {
    return key.starts_with(family) && key.substr(family.size()).starts_with(L'.');
  };
  return in(kProcessesColumnSetsKey) || in(kProcessesHighlightKey) ? Group::kFamily
                                                                   : Group::kUnread;
}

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
  for (const Group group : {Group::kUnread, Group::kFamily}) {
    for (auto it = values.end(); it != values.begin();) {
      if (values.size() <= kMostSettingsKeys && bytes <= kSettingsFileCap) {
        return values;
      }
      --it;
      if (GroupOf(it->first) == group) {
        bytes -= LineBytes(*it);
        it = values.erase(it);
      }
    }
  }
  return values;
}

}  // namespace qi::settings::detail
