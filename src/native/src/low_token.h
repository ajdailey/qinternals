#pragma once

#include <wil/resource.h>
#include <windows.h>

#include "qi/common/expected.h"

namespace qi::native {

// A primary token for a child that parses untrusted files: a restricted copy of this process's, at
// low integrity, with the Administrators group for denials only and no privilege but
// SeChangeNotifyPrivilege, which every token keeps (DISABLE_MAX_PRIVILEGE). This process may start
// a program with it whether or not it is elevated.
[[nodiscard]] Result<wil::unique_handle> MakeLowToken();

// The integrity level of `token` (TOKEN_QUERY), as SECURITY_MANDATORY_*_RID.
[[nodiscard]] Result<DWORD> IntegrityOf(HANDLE token);

// This process's token.
[[nodiscard]] Result<wil::unique_handle> OpenOwnToken(DWORD access);

}  // namespace qi::native
