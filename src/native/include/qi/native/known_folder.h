#pragma once

#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// The profile folder of this process's user (GetUserProfileDirectoryW on the process token). It
// comes from the computer's list of profiles, which only an administrator can change; the user's
// own registry values and the environment do not choose it. Loads userenv.
[[nodiscard]] Result<std::wstring> UserProfileFolder();

}  // namespace qi::native
