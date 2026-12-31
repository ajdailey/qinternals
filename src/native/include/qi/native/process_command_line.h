#pragma once

#include <string>

#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/native/system_calls.h"

namespace qi::native {

// The command line `process` started with, read from the process itself: the whole text, where the
// Process event cuts it at 1024 characters. Needs ProcessAccess::kQueryLimited. Fails with
// ERROR_NOT_SUPPORTED where this Windows build lacks the query (probe
// "NtQueryInformationProcess(ProcessCommandLineInformation)"). The kernel copies the text from the
// process's memory, which can hold it up: `calls` makes the query.
[[nodiscard]] Result<std::wstring> QueryCommandLine(const ProcessHandle& process,
                                                    const SystemCalls& calls);

}  // namespace qi::native
