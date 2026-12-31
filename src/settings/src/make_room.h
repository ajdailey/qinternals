#pragma once

#include "qi/settings/settings_file.h"

namespace qi::settings::detail {

// `values` without the keys that are too many for a file: over kMostSettingsKeys, or over
// kSettingsFileCap in bytes. The keys QInternals does not read go first, then its column sets and
// highlight choices, each group from its last key; the other keys it reads always stay, so the
// result can still be too large through one of their values.
[[nodiscard]] SettingsValues MakeRoom(SettingsValues values);

}  // namespace qi::settings::detail
