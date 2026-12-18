#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/devices.h"

namespace qi::native {

// Reads of an open file, shared by the calls that open one. `path` is for the error.

// `count` bytes from the current position; stops early at the end of the file.
[[nodiscard]] Result<std::vector<std::byte>> ReadBytes(HANDLE file, std::uint64_t count,
                                                       const std::wstring& path);

// Fails with ERROR_REPARSE_POINT_ENCOUNTERED for a link (a name-surrogate reparse tag), a folder or
// a file with a second hard link.
[[nodiscard]] Result<void> CheckSingleFile(HANDLE file, const std::wstring& path);

// The fields of QueryFileIdentity.
[[nodiscard]] Result<FileIdentityFields> IdentityOfHandle(HANDLE file);

}  // namespace qi::native
