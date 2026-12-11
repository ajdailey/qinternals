#pragma once

#include "qi/native/scoped_privilege.h"

namespace qi::native::detail {

// Enables a privilege by its SE_*_NAME. Only the native-access library's tests include this
// header, to reach privileges outside Privilege (SeTcbPrivilege, which no administrator token
// holds).
struct PrivilegeAccess {
  [[nodiscard]] static Result<ScopedPrivilege> EnableByName(const wchar_t* name) {
    return ScopedPrivilege::EnableByName(name);
  }
};

}  // namespace qi::native::detail
