#pragma once

#include "qi/common/expected.h"

namespace qi::native {

// The process-wide loader rules of both programs. Each entry point calls it first, before it starts
// a thread. For the life of the process, a DLL loaded by name then comes from System32 or an
// AddDllDirectory folder, never from the program's folder, the current folder or PATH
// (SetDefaultDllDirectories). Every DBGHELP_* variable leaves the environment: dbghelp.dll takes
// paths and behavior from them, and an elevated process starts with the variables the user's
// programs set.
[[nodiscard]] Result<void> ApplyLoaderRules();

}  // namespace qi::native
