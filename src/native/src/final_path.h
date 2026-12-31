#pragma once

#include <windows.h>

#include <string>

#include "qi/common/expected.h"

namespace qi::native {

// The final path of an open file or folder (GetFinalPathNameByHandleW, normalized), in the form
// HeldDirectory::path() documents; `name` is for the error.
[[nodiscard]] Result<std::wstring> FinalPathOf(HANDLE handle, const std::wstring& name);
// The same as the NT device path (VOLUME_NAME_NT), "\\Device\\x\\a.exe", which needs no name of the
// volume.
[[nodiscard]] Result<std::wstring> FinalNtPathOf(HANDLE handle, const std::wstring& name);

}  // namespace qi::native
