#pragma once

#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// This user's local application data folder (SHGetKnownFolderPath, FOLDERID_LocalAppData). The
// environment does not choose it: %LOCALAPPDATA% is what the program that started this one set.
// The folder can be missing. Loads shell32.
[[nodiscard]] Result<std::wstring> LocalAppDataFolder();

// The profile folder of this process's user (GetUserProfileDirectoryW on the process token). It
// comes from the computer's list of profiles, which only an administrator can change; the user's
// own registry values and the environment do not choose it. Loads userenv.
[[nodiscard]] Result<std::wstring> UserProfileFolder();

}  // namespace qi::native
