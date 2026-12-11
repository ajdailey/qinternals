#pragma once

#include <string>
#include <vector>

#include "qi/native/folders.h"

namespace qi::log::detail {

// Deletes each <name>-<pid>.log and <name>-<pid>.log.1 in `logs` older than kPruneAgeDays whose
// process has ended (native::ProcessIsRunning) and is not this one. Returns one line per file
// deleted or not deleted, for DEBUG.
[[nodiscard]] std::vector<std::wstring> PruneEndedProcessFiles(const native::HeldDirectory& logs);

}  // namespace qi::log::detail
