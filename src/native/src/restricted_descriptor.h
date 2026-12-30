#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::native::detail {

// The security descriptor of the new file `name` in `folder` under Readers::kUserAndAdministrators
// (replacing_file.h): a protected DACL that gives full access to this process's user, the
// Administrators group and SYSTEM. On a share the file's owner too, who is the user under the
// account the server knows. When a file at `name` has a DACL whose allow entries are for those
// accounts alone, with one that lets the user read and none that denies reading, that DACL instead,
// protected: it lets in the same accounts or fewer. Null where the volume keeps no access lists
// (GetVolumeInformationByHandleW without FILE_PERSISTENT_ACLS). `path` is for the error.
[[nodiscard]] Result<wil::unique_hlocal_security_descriptor> RestrictedDescriptorFor(
    HANDLE folder, std::wstring_view name, const std::wstring& path);

}  // namespace qi::native::detail
