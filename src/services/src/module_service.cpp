#include "qi/services/module_service.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "delivering_task.h"
#include "delivery.h"
#include "module_filter.h"
#include "qi/common/log_sink.h"
#include "qi/native/probes.h"
#include "qi/native/text.h"
#include "qi/paths/path_map.h"
#include "qi/query/regex.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::ModuleFilter;
using detail::TicketOf;

// What the search tasks share with the service; held by shared_ptr so a queued task keeps it.
struct ModuleSearchSources {
  explicit ModuleSearchSources(const ModuleContext& context)
      : dispatcher(context.dispatcher),
        snapshotter(snapshot::ModuleSources{
            .processes = snapshot::ChooseProcessList(*context.report, *context.log),
            .opener = std::make_unique<snapshot::NativeProcessOpener>(),
            .loader = snapshot::ChooseLoaderWalk(*context.report),
            .image_flags = snapshot::ChooseImageFlags(*context.report),
            .protected_modules = std::make_unique<snapshot::UnavailableProtectedModules>(),
            .drivers = std::make_unique<snapshot::NativeKernelDriverList>()}),
        paths(std::make_unique<paths::SystemDeviceSource>()),
        fold(std::make_shared<const query::CaseTable>(native::UpperCaseTable())) {}

  workers::Dispatcher* dispatcher;
  snapshot::ModuleSnapshotter snapshotter;
  paths::PathMap paths;
  std::shared_ptr<const query::CaseTable> fold;
};

// The image name of `pid` in `snapshot`, empty when the snapshot lacks it.
[[nodiscard]] std::wstring_view ProcessName(const snapshot::ModuleSnapshot& snapshot,
                                            std::uint32_t pid) {
  const auto found = std::ranges::lower_bound(
      snapshot.processes, pid, {},
      [](const snapshot::ModuleProcess& process) { return process.key.pid; });
  return found != snapshot.processes.end() && found->key.pid == pid ? std::wstring_view(found->name)
                                                                    : std::wstring_view();
}

// One search, run on an I/O worker.
[[nodiscard]] Result<ModuleSearchResult> RunSearch(ModuleSearchSources& sources,
                                                   const ModuleQuery& query,
                                                   const std::stop_token& stop) {
  std::expected<ModuleFilter, query::RegexError> filter = ModuleFilter::Make(query, sources.fold);
  if (!filter) {
    return std::unexpected(
        Error::Win32(kErrorInvalidParameter, L"module search: the regular expression is refused"));
  }
  Result<std::shared_ptr<const snapshot::ModuleSnapshot>> taken =
      sources.snapshotter.TakeModules({.pid = query.pid, .process = query.process}, stop);
  if (!taken) {
    return std::unexpected(taken.error());
  }
  const std::shared_ptr<const snapshot::ModuleSnapshot> snapshot = *std::move(taken);
  auto rows = std::make_shared<std::vector<FoundModule>>();
  for (const snapshot::ModuleRow& row : snapshot->rows) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"module search canceled"));
    }
    FoundModule found{
        .row = row,
        .process_name = std::wstring(ProcessName(*snapshot, row.process.pid)),
        .path = row.loader_path.empty() ? sources.paths.ToDisplay(row.nt_path) : row.loader_path};
    if (filter->Shows(found, stop)) {
      rows->push_back(std::move(found));
    }
  }
  ModuleSearchResult result{.rows = std::move(rows),
                            .processes = snapshot->processes.size(),
                            .failures = {},
                            .taken = snapshot->taken};
  for (const snapshot::ModuleProcess& process : snapshot->processes) {
    if (!process.failure.empty()) {
      result.failures.push_back(ModuleFailure{.process = process.key,
                                              .process_name = process.name,
                                              .error = process.failure,
                                              .drivers_withheld = process.drivers_withheld});
    }
  }
  return result;
}

class SystemModuleService final : public ModuleService {
 public:
  explicit SystemModuleService(const ModuleContext& context)
      : workers_(context.workers), sources_(std::make_shared<ModuleSearchSources>(context)) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    if (!regex) {
      return std::nullopt;
    }
    const std::expected<query::Regex, query::RegexError> compiled = query::Regex::Compile(pattern);
    return compiled ? std::nullopt : std::optional<query::RegexError>(compiled.error());
  }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Search(ModuleQuery query, std::uint64_t generation, BusyGuard busy,
                Completion<ModuleSearchResult> done) override {
    auto work = [sources = sources_, input = std::move(query)](const std::stop_token& stop) {
      return RunSearch(*sources, input, stop);
    };
    if (busy.raises_busy()) {
      return TicketOf(workers_->Submit(
          workers::Pool::kIo, L"module snapshot",
          DeliveringTask(MakeDelivery(L"module snapshot result", generation, std::move(busy),
                                      Busy::kBusy, std::move(done)),
                         std::move(work))));
    }
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"module refresh",
        DeliveringTask(MakeDelivery(L"module refresh result", generation, std::move(busy),
                                    Busy::kContinuous, std::move(done)),
                       std::move(work))));
  }

 private:
  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) {
    return std::make_unique<detail::Delivery<T>>(*sources_->dispatcher, name, generation,
                                                 std::move(busy), stated, std::move(done));
  }

  workers::Workers* workers_;
  std::shared_ptr<ModuleSearchSources> sources_;
};

}  // namespace

std::unique_ptr<ModuleService> MakeModuleService(const ModuleContext& context) {
  return std::make_unique<SystemModuleService>(context);
}

}  // namespace qi::services
