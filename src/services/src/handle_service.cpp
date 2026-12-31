#include "qi/services/handle_service.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "delivering_task.h"
#include "delivery.h"
#include "found_bytes.h"
#include "handle_filter.h"
#include "qi/common/log_sink.h"
#include "qi/names/name_resolver.h"
#include "qi/names/name_sources.h"
#include "qi/native/probes.h"
#include "qi/native/text.h"
#include "qi/native/threads.h"
#include "qi/paths/path_map.h"
#include "qi/query/regex.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/terminable.h"
#include "qi/workers/workers.h"
#include "token_accounts.h"

namespace qi::services {
namespace {

using detail::DeliveringTask;
using detail::FoundBytes;
using detail::HandleFilter;
using detail::TicketOf;

constexpr std::chrono::milliseconds kBatchInterval{100};
constexpr std::size_t kBatchRows = 4096;
constexpr std::uint32_t kErrorNotEnoughQuota = 1816;  // ERROR_NOT_ENOUGH_QUOTA

// What the search tasks share with the service; held by shared_ptr so a queued task keeps it.
struct HandleSources {
  explicit HandleSources(const HandleContext& context)
      : dispatcher(context.dispatcher),
        names_worker(&context.workers->Terminable(L"names")),
        report(*context.report),
        snapshotter(snapshot::ChooseHandleTable(*context.report),
                    snapshot::ChooseProcessList(*context.report, *context.log),
                    std::make_unique<snapshot::NativeProcessOpener>()),
        paths(std::make_unique<paths::SystemDeviceSource>()),
        fold(std::make_shared<const query::CaseTable>(native::UpperCaseTable())),
        accounts(*context.workers, snapshot::NativeAccountLookup()) {}

  workers::Dispatcher* dispatcher;
  workers::TerminableWorker* names_worker;
  native::ProbeReport report;
  snapshot::HandleSnapshotter snapshotter;
  paths::PathMap paths;
  std::shared_ptr<const query::CaseTable> fold;
  detail::TokenAccounts accounts;
};

// Posts rows and progress to the controller thread at most every kBatchInterval, or every
// kBatchRows rows.
class BatchPoster {
 public:
  BatchPoster(workers::Dispatcher& dispatcher, std::uint64_t generation,
              std::shared_ptr<Updates<HandleBatch>> updates, std::size_t total)
      : dispatcher_(&dispatcher),
        generation_(generation),
        updates_(std::move(updates)),
        last_(std::chrono::steady_clock::now()) {
    batch_.total = total;
  }

  void Add(std::optional<FoundHandle> found) {
    ++batch_.done;
    if (found) {
      batch_.rows.push_back(*std::move(found));
      ++posted_rows_;
    }
    if (batch_.rows.size() >= kBatchRows ||
        std::chrono::steady_clock::now() - last_ >= kBatchInterval) {
      Flush();
    }
  }

  void Flush() {
    last_ = std::chrono::steady_clock::now();
    HandleBatch next{.rows = {}, .done = batch_.done, .total = batch_.total};
    // A failed post (out of memory) throws out of the search, which then fails.
    dispatcher_->Post(L"handle batch", [updates = updates_, generation = generation_,
                                        batch = std::exchange(batch_, std::move(next))] {
      (*updates)(generation, batch);
    });
  }

  [[nodiscard]] std::size_t found() const noexcept { return posted_rows_; }

 private:
  workers::Dispatcher* dispatcher_;
  std::uint64_t generation_;
  std::shared_ptr<Updates<HandleBatch>> updates_;
  std::chrono::steady_clock::time_point last_;
  HandleBatch batch_;
  std::size_t posted_rows_ = 0;
};

// One search, run on an I/O worker.
[[nodiscard]] Result<HandleSearchResult> RunSearch(HandleSources& sources, const HandleQuery& query,
                                                   std::uint64_t generation,
                                                   std::shared_ptr<Updates<HandleBatch>> updates,
                                                   const std::stop_token& stop) {
  const auto canceled = []() -> std::unexpected<Error> {
    return std::unexpected(Error::Win32(kErrorCancelled, L"handle search canceled"));
  };
  std::expected<HandleFilter, query::RegexError> filter = HandleFilter::Make(query, sources.fold);
  if (!filter) {
    return std::unexpected(
        Error::Win32(kErrorInvalidParameter, L"handle search: the regular expression is refused"));
  }
  Result<std::shared_ptr<const snapshot::HandleSnapshot>> taken = sources.snapshotter.Take(stop);
  // No process handle stays open between searches; one another search uses closes with it.
  sources.snapshotter.ReleaseHandles();
  if (!taken) {
    return std::unexpected(taken.error());
  }
  const std::shared_ptr<const snapshot::HandleSnapshot> snapshot = *std::move(taken);
  names::NameResolver resolver(
      names::ChooseNameSources(sources.report, *sources.names_worker),
      [snapshot](std::uint32_t pid) {
        const snapshot::HandleProcess* process = snapshot::FindHandleProcess(*snapshot, pid);
        return process != nullptr ? process->name : std::wstring();
      },
      sources.accounts.Callback());
  const auto process_name = [&snapshot](const snapshot::HandleRow& row) {
    const snapshot::HandleProcess* process =
        row.listed ? snapshot::FindHandleProcess(*snapshot, row.process.pid) : nullptr;
    return process != nullptr ? std::wstring_view(process->name) : std::wstring_view();
  };
  // Tokens last: their account lookup can wait on a domain controller.
  std::vector<const snapshot::HandleRow*> selected;
  std::vector<const snapshot::HandleRow*> tokens;
  for (const snapshot::HandleRow& row : snapshot->rows) {
    const std::wstring_view type = resolver.types().Name(row.type_index);
    if (filter->Selects({.pid = row.process.pid, .process = process_name(row), .type = type})) {
      (type == names::kTokenType ? tokens : selected).push_back(&row);
    }
  }
  HandleSearchResult result{.snapshot = snapshot->rows.size(),
                            .searched = selected.size() + tokens.size(),
                            .found = 0,
                            .pending_io = 0,
                            .types = resolver.types().Names(),
                            .taken = snapshot->taken};
  BatchPoster poster(*sources.dispatcher, generation, std::move(updates), result.searched);
  constexpr std::size_t kMiB = std::size_t{1} << 20U;
  FoundBytes bytes;
  // The rows found so far stay shown, with this error.
  const auto full = [&poster] {
    poster.Flush();
    return std::unexpected(Error::Win32(
        kErrorNotEnoughQuota,
        std::format(L"handle search ended: the handles found take more than {} MiB of memory; "
                    L"search by process or type",
                    FoundBytes::kMost / kMiB)));
  };
  const auto name_rows = [&](const std::vector<const snapshot::HandleRow*>& rows) -> Result<void> {
    for (const snapshot::HandleRow* row : rows) {
      if (stop.stop_requested()) {
        return canceled();
      }
      names::HandleName name = resolver.Resolve({.process = row->process,
                                                 .listed = row->listed,
                                                 .handle = row->handle,
                                                 .type_index = row->type_index,
                                                 .object = row->object},
                                                stop);
      if (name.reason == names::NameReason::kPendingIo) {
        ++result.pending_io;
      }
      FoundHandle found{.process = row->process,
                        .process_name = std::wstring(process_name(*row)),
                        .handle = row->handle,
                        .type = std::wstring(resolver.types().Name(row->type_index)),
                        .access = row->access,
                        .object = row->object,
                        .attributes = row->attributes,
                        .name = sources.paths.ToDisplay(name.name),
                        .nt_name = std::move(name.name),
                        .reason = name.reason,
                        .detail = std::move(name.detail)};
      const bool shown = filter->Shows(found, stop);
      if (shown && !bytes.Add(found)) {
        return full();
      }
      poster.Add(shown ? std::optional<FoundHandle>(std::move(found)) : std::nullopt);
    }
    return {};
  };
  if (Result<void> named = name_rows(selected); !named) {
    return std::unexpected(named.error());
  }
  {
    const native::BackgroundModeScope background;
    if (Result<void> named = name_rows(tokens); !named) {
      return std::unexpected(named.error());
    }
  }
  poster.Flush();
  result.found = poster.found();
  return result;
}

class SystemHandleService final : public HandleService {
 public:
  explicit SystemHandleService(const HandleContext& context)
      : workers_(context.workers), sources_(std::make_shared<HandleSources>(context)) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    if (!regex) {
      return std::nullopt;
    }
    const std::expected<query::Regex, query::RegexError> compiled = query::Regex::Compile(pattern);
    return compiled ? std::nullopt : std::optional<query::RegexError>(compiled.error());
  }

  // Each Submit states its site's busy kind in the Delivery it builds (BusyCoverageTest).
  Ticket Search(HandleQuery query, std::uint64_t generation, BusyGuard busy,
                Updates<HandleBatch> batches, Completion<HandleSearchResult> done) override {
    auto work = [sources = sources_, input = std::move(query), generation,
                 updates = std::make_shared<Updates<HandleBatch>>(std::move(batches))](
                    const std::stop_token& stop) {
      return RunSearch(*sources, input, generation, updates, stop);
    };
    if (busy.raises_busy()) {
      return TicketOf(workers_->Submit(
          workers::Pool::kIo, L"handle search",
          DeliveringTask(MakeDelivery(L"handle search result", generation, std::move(busy),
                                      Busy::kBusy, std::move(done)),
                         std::move(work))));
    }
    return TicketOf(workers_->Submit(
        workers::Pool::kIo, L"handle refresh",
        DeliveringTask(MakeDelivery(L"handle refresh result", generation, std::move(busy),
                                    Busy::kContinuous, std::move(done)),
                       std::move(work))));
  }

  Ticket Sort(std::shared_ptr<const std::vector<FoundHandle>> rows, HandleOrder order,
              std::uint64_t generation, BusyGuard busy,
              Completion<std::vector<std::uint32_t>> done) override {
    auto work = [input = std::move(rows), order](const std::stop_token& /*stop*/) {
      return Result<std::vector<std::uint32_t>>(SortHandles(*input, order));
    };
    if (busy.raises_busy()) {
      return TicketOf(workers_->Submit(
          workers::Pool::kCpu, L"handle sort",
          DeliveringTask(MakeDelivery(L"handle sort result", generation, std::move(busy),
                                      Busy::kBusy, std::move(done)),
                         std::move(work))));
    }
    return TicketOf(workers_->Submit(
        workers::Pool::kCpu, L"handle resort",
        DeliveringTask(MakeDelivery(L"handle resort result", generation, std::move(busy),
                                    Busy::kContinuous, std::move(done)),
                       std::move(work))));
  }

  void Discard(std::shared_ptr<const std::vector<FoundHandle>> rows) override {
    static_cast<void>(workers_->Submit(
        workers::Pool::kCpu, L"handle discard",
        [held = std::move(rows)](const std::stop_token& /*stop*/) mutable { held.reset(); }));
  }

  Ticket RunEvery(std::chrono::milliseconds period, std::uint64_t generation, Tick tick) override {
    const workers::TimerHandle timer = workers_->Every(
        period, workers::Pool::kCpu, L"handle auto-refresh",
        [dispatcher = sources_->dispatcher, shared = std::make_shared<Tick>(std::move(tick)),
         generation](const std::stop_token& /*stop*/) {
          dispatcher->Post(L"handle auto-refresh tick",
                           [shared, generation] { (*shared)(generation); });
        });
    return Ticket([timer] { timer.Cancel(); });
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
  std::shared_ptr<HandleSources> sources_;
};

}  // namespace

std::unique_ptr<HandleService> MakeHandleService(const HandleContext& context) {
  return std::make_unique<SystemHandleService>(context);
}

}  // namespace qi::services
