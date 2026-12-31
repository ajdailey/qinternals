#pragma once

#include "qi/settings/settings_file.h"

namespace qi::settings::detail {

// `values` without the keys that are too many for a file: over kMostSettingsKeys, or over
// kSettingsFileCap in bytes. The keys this version does not read (LongestValueOf) go first, from
// the last key; then those it reads with a value longer than it writes, of which a column set keeps
// its key without a value: the sets after it stay in the list. What is left always fits, so no
// choice the user made is left out.
[[nodiscard]] SettingsValues MakeRoom(SettingsValues values);

}  // namespace qi::settings::detail
