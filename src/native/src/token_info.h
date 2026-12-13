#pragma once

#include <windows.h>

#include "qi/common/expected.h"
#include "qi/native/values.h"

namespace qi::native {

// GetTokenInformation(TokenUser) on `token`, which needs TOKEN_QUERY.
[[nodiscard]] Result<UserSid> ReadTokenUser(HANDLE token);

}  // namespace qi::native
