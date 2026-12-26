#include "qi/services/module_service.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "delivering_task.h"
#include "delivery.h"
#include "module_search.h"
#include "qi/common/log_sink.h"
#include "qi/enrich/enricher.h"
#include "qi/native/probes.h"
#include "qi/paths/path_map.h"
#include "qi/query/regex.h"
#include "qi/snapshot/module_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::TicketOf;

[[nodiscard]] snapshot::ModuleSources SystemSources(const ModuleContext& context) {
  return {.processes = snapshot::ChooseProcessList(*context.report, *context.log),
          .opener = std::make_unique<snapshot::NativeProcessOpener>(),
          .loader = snapshot::ChooseLoaderWalk(*context.report, context.reads),
          .image_flags = snapshot::ChooseImageFlags(*context.report),
          .drivers = std::make_unique<snapshot::NativeKernelDriverList>(),
          .headers = std::make_unique<snapshot::FileHeaderReader>(),
          .system_views = snapshot::ChooseSystemViews(*context.workers, *context.log)};
}

class SystemModuleService final : public ModuleService {
 public:
  explicit SystemModuleService(const ModuleContext& context)
      : workers_(context.workers),
        dispatcher_(context.dispatcher),
        sources_(std::make_shared<detail::ModuleSearchSources>(
            SystemSources(context), std::make_unique<paths::SystemDeviceSource>(),
            *context.enricher)) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    if (!regex) {
      return std::nullopt;
    }
    const std::expected<query::Regex, query::RegexError> compiled = query::Regex::Compile(pattern);
    return compiled ? std::nullopt : std::optional<query::RegexError>(compiled.error());
  }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Search(ModuleQuery query, std::optional<ModuleOrder> order, std::uint64_t generation,
                BusyGuard busy, Updates<ModuleCheckProgress> progress,
                Completion<ModuleSearchResult> done) override {
    auto work = [sources = sources_, input = std::move(query), order,
                 report = Reporter(generation, std::move(progress))](const std::stop_token& stop) {
      return detail::RunModuleSearch(*sources, input, order, report, stop);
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

  Ticket Sort(std::shared_ptr<const std::vector<FoundModule>> rows, ModuleOrder order,
              std::uint64_t generation, BusyGuard busy,
              Completion<std::vector<std::uint32_t>> done) override {
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"module sort",
        DeliveringTask(MakeDelivery(L"module sort result", generation, std::move(busy), Busy::kBusy,
                                    std::move(done)),
                       [input = std::move(rows), order](const std::stop_token& /*stop*/) {
                         return Result<std::vector<std::uint32_t>>(SortModules(*input, order));
                       })));
  }

  void Discard(std::shared_ptr<const std::vector<FoundModule>> rows) override {
    static_cast<void>(workers_->Submit(
        workers::Pool::kCpu, L"module discard",
        [held = std::move(rows)](const std::stop_token& /*stop*/) mutable { held.reset(); }));
  }

  Ticket RunEvery(std::chrono::milliseconds period, std::uint64_t generation, Tick tick) override {
    const workers::TimerHandle timer =
        workers_->Every(period, workers::Pool::kCpu, L"module auto-refresh",
                        [dispatcher = dispatcher_, shared = std::make_shared<Tick>(std::move(tick)),
                         generation](const std::stop_token& /*stop*/) {
                          dispatcher->Post(L"module auto-refresh tick",
                                           [shared, generation] { (*shared)(generation); });
                        });
    return Ticket([timer] { timer.Cancel(); });
  }

 private:
  // What a search calls on its worker with each count. The controller's callback runs, and ends,
  // on the controller thread or with the task.
  [[nodiscard]] std::function<void(const ModuleCheckProgress&)> Reporter(
      std::uint64_t generation, Updates<ModuleCheckProgress> progress) {
    if (!progress) {
      return nullptr;
    }
    return [dispatcher = dispatcher_, generation,
            shared = std::make_shared<Updates<ModuleCheckProgress>>(std::move(progress))](
               const ModuleCheckProgress& count) {
      dispatcher->Post(L"module check progress",
                       [shared, generation, count] { (*shared)(generation, count); });
    };
  }

  template <typename T>
  [[nodiscard]] std::unique_ptr<detail::Delivery<T>> MakeDelivery(workers::TaskName name,
                                                                  std::uint64_t generation,
                                                                  BusyGuard busy, Busy stated,
                                                                  Completion<T> done) {
    return std::make_unique<detail::Delivery<T>>(*dispatcher_, name, generation, std::move(busy),
                                                 stated, std::move(done));
  }

  workers::Workers* workers_;
  workers::Dispatcher* dispatcher_;
  std::shared_ptr<detail::ModuleSearchSources> sources_;
};

}  // namespace

std::unique_ptr<ModuleService> MakeModuleService(const ModuleContext& context) {
  return std::make_unique<SystemModuleService>(context);
}

}  // namespace qi::services
