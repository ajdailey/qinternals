#pragma once

#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/module_snapshot.h"

namespace qi::services::detail {

// The path a row's file is opened by: the NT path of the mapped file under \\?\GLOBALROOT. The
// loader path only for a row without one, since the process can write its loader list: never for a
// row whose NT path cannot be opened. Empty for a row without a file.
[[nodiscard]] std::wstring CheckedPath(const snapshot::ModuleRow& row);

// Sets the facts of every row with a file, one check per distinct path, and waits for them: normal
// requests, so files on a share are checked too. With `unverified_only`, then drops the rows whose
// verdict is kVerified. Fails with ERROR_CANCELLED once `stop` is requested or the shutdown has
// begun, and with its error when a thread for a check or an answer is missing; the waiting checks
// are then dropped. Call it from an I/O worker: the answers come on another one.
[[nodiscard]] Result<void> CheckModules(enrich::Enricher& enricher, const ModuleCheck& check,
                                        std::vector<FoundModule>& rows,
                                        const std::stop_token& stop);

}  // namespace qi::services::detail
