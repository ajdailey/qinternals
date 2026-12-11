#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "layouts/layout_table.h"
#include "qi/common/expected.h"
#include "qi/native/text.h"  // EqualsIgnoringCase, for the callers of this header.

namespace qi::native {

// The address of the process's PEB: the native PEB (ProcessBasicInformation) for k64, the PEB32
// (ProcessWow64Information) for kWow64, which is 0 for a process that is not WOW64. `process`
// needs PROCESS_QUERY_LIMITED_INFORMATION.
[[nodiscard]] Result<std::uint64_t> QueryPebAddress(HANDLE process, layouts::ProcessWidth width);

// The full path of a module loaded in this process (GetModuleFileNameW, any length); null names
// the executable.
[[nodiscard]] Result<std::wstring> ModuleFileName(HMODULE module);

// The part of `path` after its last backslash.
[[nodiscard]] std::wstring_view FileNamePart(std::wstring_view path) noexcept;

}  // namespace qi::native
