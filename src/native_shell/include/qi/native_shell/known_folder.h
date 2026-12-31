#pragma once

#include <string>

#include "qi/common/expected.h"

namespace qi::native_shell {

// This user's local application data folder (SHGetKnownFolderPath, FOLDERID_LocalAppData). The
// environment does not choose it: %LOCALAPPDATA% is what the program that started this one set.
// The folder can be missing. Loads shell32 for good: it starts threads.
[[nodiscard]] Result<std::wstring> LocalAppDataFolder();

}  // namespace qi::native_shell
