#pragma once

#include <string>

#include "qi/common/expected.h"
#include "qi/native/processes.h"

namespace qi::native {

// The command line `process` started with, read from the process itself: the whole text, where the
// Process event cuts it at 1024 characters. Needs ProcessAccess::kQueryLimited. Fails with
// ERROR_NOT_SUPPORTED where this Windows build lacks the query (probe
// "NtQueryInformationProcess(ProcessCommandLineInformation)").
[[nodiscard]] Result<std::wstring> QueryCommandLine(const ProcessHandle& process);

}  // namespace qi::native
