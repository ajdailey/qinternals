#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"

namespace qi::services::detail {

// The path a file is opened by: its NT path under \\?\GLOBALROOT, the Win32 path only without one.
// Empty without either.
[[nodiscard]] std::wstring CheckedPath(const CheckedFile& file);
// What the Enricher opens for `file`: CheckedPath, the image of its process, or a stated path.
[[nodiscard]] enrich::FileTarget TargetOf(const CheckedFile& file);

// Sets the facts of every row with a file, one check per distinct file, and waits for them: normal
// requests, so files on a share are checked too, unless `check` was not asked for. `progress` as
// FileAnswers::Wait's. With `unverified_only`, then drops the rows whose
// verdict is kVerified. Fails with ERROR_CANCELLED once `stop` is requested or the shutdown has
// begun, and with its error when a thread for a check or an answer is missing; the waiting checks
// are then dropped. Call it from an I/O worker: the answers come on another one.
// The NT path of the file `process` maps at `base` now; an error once the process or the mapping
// is gone.
using MappedNameOf =
    std::function<Result<std::wstring>(const ProcessKey& process, std::uint64_t base)>;
// A row takes the answer of another row's check only when, with the file locked at its path
// (enrich::Enricher::WhileLocked; a mapped data file unlocked), `mapped_name` gives the row's own
// NT path at its base, or fails because its process or mapping is gone; else its facts read
// kChanged. On FAT and exFAT (enrich::FileSource::LockedFile::entry_place_ids) each such row is
// checked by itself instead. Empty: no row is read again.
[[nodiscard]] Result<void> CheckModules(
    enrich::Enricher& enricher, const ModuleCheck& check, std::vector<FoundModule>& rows,
    const std::function<void(const ModuleCheckProgress&)>& progress, const std::stop_token& stop,
    const MappedNameOf& mapped_name = {});

}  // namespace qi::services::detail
