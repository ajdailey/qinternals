#pragma once

#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// This user's local application data folder (SHGetKnownFolderPath, FOLDERID_LocalAppData). The
// environment does not choose it: %LOCALAPPDATA% is what the program that started this one set.
// The folder can be missing. Loads shell32.
[[nodiscard]] Result<std::wstring> LocalAppDataFolder();

}  // namespace qi::native
