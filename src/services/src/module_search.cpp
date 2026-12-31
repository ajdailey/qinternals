#include "module_search.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mapped_name.h"
#include "module_checks.h"
#include "module_filter.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/modules.h"
#include "qi/native/processes.h"
#include "qi/native/text.h"
#include "qi/paths/file_identity.h"
#include "qi/paths/path_map.h"
#include "qi/paths/share.h"
#include "qi/query/regex.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/module_snapshotter.h"

namespace qi::services::detail {
namespace {

// The image name of `pid` in `snapshot`, empty when the snapshot lacks it.
// The file each process maps at a base now (native::QueryMappedFileName), through one handle per
// process for one search.
class MappingReader {
 public:
  [[nodiscard]] Result<std::wstring> operator()(const ProcessKey& process, std::uint64_t base) {
    auto found = handles_.find(process);
    if (found == handles_.end()) {
      found = handles_.emplace(process, Open(process)).first;
    }
    if (!found->second) {
      return std::unexpected(found->second.error());
    }
    return native::QueryMappedFileName(found->second->get(), base);
  }

 private:
  // `process`, refused once its PID names another one.
  [[nodiscard]] static Result<native::ProcessHandle> Open(const ProcessKey& process) {
    Result<native::ProcessHandle> handle =
        native::ProcessHandle::Open(process.pid, native::ProcessAccess::kQueryLimited);
    const Result<native::ProcessTimes> times =
        handle ? handle->Times() : Result<native::ProcessTimes>(std::unexpected(handle.error()));
    if (!times) {
      return std::unexpected(times.error());
    }
    if (times->create != process.create_time) {
      return std::unexpected(Error::Win32(kErrorInvalidParameter, L"the process has exited"));
    }
    return handle;
  }

  std::map<ProcessKey, Result<native::ProcessHandle>> handles_;
};

[[nodiscard]] std::wstring_view ProcessName(const snapshot::ModuleSnapshot& snapshot,
                                            std::uint32_t pid) {
  const auto found = std::ranges::lower_bound(
      snapshot.processes, pid, {},
      [](const snapshot::ModuleProcess& process) { return process.key.pid; });
  return found != snapshot.processes.end() && found->key.pid == pid ? std::wstring_view(found->name)
                                                                    : std::wstring_view();
}

// Adds a row per failure to `rows`, which stay by PID, after the rows of a process read in part.
void AddFailures(std::vector<FoundModule>& rows, const std::vector<ModuleFailure>& failures) {
  const auto found = static_cast<std::ptrdiff_t>(rows.size());
  for (const ModuleFailure& failure : failures) {
    FoundModule row;
    row.row.process = failure.process;
    row.process_name = failure.process_name;
    row.failure = failure.error;
    row.drivers_withheld = failure.drivers_withheld;
    rows.push_back(std::move(row));
  }
  std::ranges::inplace_merge(rows, rows.begin() + found, {},
                             [](const FoundModule& module) { return module.row.process.pid; });
}

}  // namespace

ModuleSearchSources::ModuleSearchSources(snapshot::ModuleSources system,
                                         std::unique_ptr<paths::DeviceSource> devices,
                                         enrich::Enricher& files)
    : snapshotter(std::move(system)),
      paths(std::move(devices)),
      fold(std::make_shared<const query::CaseTable>(native::UpperCaseTable())),
      enricher(&files) {}

Result<ModuleSearchResult> RunModuleSearch(
    ModuleSearchSources& sources, const ModuleQuery& query, const std::optional<ModuleOrder>& order,
    const std::function<void(const ModuleCheckProgress&)>& progress, const std::stop_token& stop) {
  std::expected<ModuleFilter, query::RegexError> filter = ModuleFilter::Make(query, sources.fold);
  if (!filter) {
    return std::unexpected(
        Error::Win32(kErrorInvalidParameter, L"module search: the regular expression is refused"));
  }
  Result<std::shared_ptr<const snapshot::ModuleSnapshot>> taken =
      sources.snapshotter.TakeModules({.pid = query.pid,
                                       .process = query.process,
                                       .share_headers = query.share_headers,
                                       .views_reuse = query.views_reuse},
                                      stop);
  // No handle stays open between searches; one another search uses closes with it.
  sources.snapshotter.ReleaseHandles();
  if (!taken) {
    return std::unexpected(taken.error());
  }
  const std::shared_ptr<const snapshot::ModuleSnapshot> snapshot = *std::move(taken);
  MappedNames names([](const std::wstring& path) { return paths::Identify(path); },
                    [&sources](const std::wstring& path) { return sources.paths.ToNt(path); },
                    [](std::wstring_view path) { return paths::OnShare(path); });
  auto rows = std::make_shared<std::vector<FoundModule>>();
  for (const snapshot::ModuleRow& row : snapshot->rows) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"module search canceled"));
    }
    const std::wstring mapped = sources.paths.ToDisplay(row.nt_path);
    FoundModule found{.row = row,
                      .process_name = std::wstring(ProcessName(*snapshot, row.process.pid)),
                      .path = ShownPath(row, mapped),
                      .file = detail::ShellPath(mapped)};
    if (found.file.empty()) {
      found.file = detail::ShellPath(row.loader_path);
    }
    if (filter->Shows(found, stop)) {
      if (names.Differ({.shown = sources.paths.ToDisplay(found.path),
                        .nt_path = row.nt_path,
                        .mapped = mapped})) {
        found.mapped_file = mapped;
      }
      rows->push_back(std::move(found));
    }
  }
  if (query.check) {
    const auto mappings = std::make_shared<MappingReader>();
    if (Result<void> checked =
            CheckModules(*sources.enricher, *query.check, *rows, progress, stop,
                         [mappings](const ProcessKey& process, std::uint64_t base) {
                           return (*mappings)(process, base);
                         });
        !checked) {
      return std::unexpected(checked.error());
    }
  }
  ModuleSearchResult result{.rows = nullptr,
                            .modules = rows->size(),
                            .processes = snapshot->processes.size(),
                            .failures = {},
                            .system_views = {},
                            .taken = snapshot->taken};
  for (const snapshot::ModuleProcess& process : snapshot->processes) {
    if (!process.failure.empty()) {
      result.failures.push_back(ModuleFailure{.process = process.key,
                                              .process_name = process.name,
                                              .error = process.failure,
                                              .drivers_withheld = process.drivers_withheld});
    } else if (query.mapped_views && !query.relocated_only &&
               (process.views != snapshot::SystemViewsRead::kRead || process.unnamed_views > 0)) {
      result.system_views = {
          .read = process.views, .error = process.views_failure, .unnamed = process.unnamed_views};
    }
  }
  if (filter->ShowsFailures()) {
    AddFailures(*rows, result.failures);
  }
  if (order) {
    result.order = SortModules(*rows, *order);
  }
  if (stop.stop_requested()) {  // It can have cut a pattern short, or come during the sort.
    return std::unexpected(Error::Win32(kErrorCancelled, L"module search canceled"));
  }
  result.by_base = IndexByBase(*rows);
  result.rows = std::move(rows);
  return result;
}

}  // namespace qi::services::detail
