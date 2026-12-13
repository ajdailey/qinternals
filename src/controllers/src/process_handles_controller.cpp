#include "qi/controllers/process_handles_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/services/busy.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kQueryKind = 0;
constexpr std::size_t kOperationCount = 1;

struct Rule {
  ProcessHandleCommand command;
  bool (*enabled)(bool stopped);
};

// The enablement table: one rule per command, in ProcessHandleCommand order.
constexpr std::array<Rule, kProcessHandleCommandCount> kRules{{
    {.command = ProcessHandleCommand::kCopyName, .enabled = [](bool stopped) { return !stopped; }},
}};

// Whether `row` is of `process`: the PID, and the create time where both are known.
[[nodiscard]] bool IsOf(const services::FoundHandle& row, const ProcessKey& process) {
  return row.process.pid == process.pid &&
         (row.process.create_time == 0 || process.create_time == 0 ||
          row.process.create_time == process.create_time);
}

}  // namespace

ProcessHandlesController::ProcessHandlesController(services::HandleService& service,
                                                   ProcessHandlesView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

ProcessHandlesController::~ProcessHandlesController() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void ProcessHandlesController::Start() { Publish(); }

void ProcessHandlesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  ticket_.Cancel();
  ticket_ = services::Ticket();
  querying_ = false;
  if (search_ == SearchState::kSearching) {
    search_ = SearchState::kCanceled;
  }
  Publish();
}

void ProcessHandlesController::Follow(std::optional<ProcessKey> process, std::uint64_t snapshot,
                                      std::optional<std::uint32_t> handle_count) {
  if (stopped()) {
    return;
  }
  const Target next{.process = process, .snapshot = snapshot, .handle_count = handle_count};
  if (next == wanted_) {
    return;
  }
  const bool other_process = next.process != wanted_.process;
  wanted_ = next;
  if (other_process) {
    // The query in flight and the rows shown are of another process.
    ticket_.Cancel();
    ticket_ = services::Ticket();
    static_cast<void>(NextGeneration(kQueryKind));
    querying_ = false;
    queried_.reset();
    rest_until_ = 0;
    ShowNoRows();
  }
  Update();
  Publish();
}

void ProcessHandlesController::SetVisible(bool visible) {
  if (stopped() || visible == visible_) {
    return;
  }
  visible_ = visible;
  Update();
  Publish();
}

void ProcessHandlesController::SetNtPaths(bool nt_paths) {
  if (stopped()) {
    return;
  }
  nt_paths_ = nt_paths;
  Publish();
}

void ProcessHandlesController::Update() {
  if (stopped() || !visible_ || querying_ || !wanted_.process) {
    return;
  }
  // The same process again: only for another handle count, and after the rest.
  if (queried_ && queried_->process == wanted_.process &&
      (queried_->handle_count == wanted_.handle_count || wanted_.snapshot <= rest_until_)) {
    return;
  }
  StartQuery(*wanted_.process);
}

void ProcessHandlesController::StartQuery(const ProcessKey& process) {
  queried_ = wanted_;
  arriving_ = std::make_shared<std::vector<services::FoundHandle>>();
  search_ = SearchState::kSearching;
  failure_.clear();
  const std::uint64_t generation = NextGeneration(kQueryKind);
  ticket_ = service_.Search(
      services::HandleQuery{.pattern = {},
                            .regex = false,
                            .type = {},
                            .unnamed = true,
                            .pid = process.pid,
                            .process = {}},
      generation, Enter(kQueryKind, services::Busy::kContinuous),
      WhileAlive([this](std::uint64_t batch_generation, const services::HandleBatch& batch) {
        OnBatch(batch_generation, batch);
      }),
      WhileAlive(
          [this](std::uint64_t done_generation, Result<services::HandleSearchResult> result) {
            OnDone(done_generation, std::move(result));
          }));
  querying_ = true;  // Last: after a throw the next change starts one.
}

void ProcessHandlesController::OnBatch(std::uint64_t generation,
                                       const services::HandleBatch& batch) {
  if (!IsCurrent(kQueryKind, generation) || !queried_ || !queried_->process) {
    return;
  }
  for (const services::FoundHandle& row : batch.rows) {
    if (IsOf(row, *queried_->process)) {
      arriving_->push_back(row);
    }
  }
}

void ProcessHandlesController::OnDone(std::uint64_t generation,
                                      Result<services::HandleSearchResult> result) {
  if (!IsCurrent(kQueryKind, generation)) {
    Publish();  // The background count fell.
    return;
  }
  ticket_ = services::Ticket();
  querying_ = false;
  // The rest is at least as long as the query took: the snapshots that arrived during it, plus one,
  // pass before the next query of this process starts.
  const std::uint64_t elapsed = queried_ ? wanted_.snapshot - queried_->snapshot : 0;
  rest_until_ = wanted_.snapshot + elapsed + 1;
  if (result) {
    search_ = SearchState::kDone;
    taken_ = result->taken;
    rows_ = std::move(arriving_);
    view_.ShowRows(rows_);
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
    queried_.reset();  // Not shown: the next change or show queries again.
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  arriving_.reset();
  Update();  // After a cancel, the process queries again.
  Publish();
}

void ProcessHandlesController::ShowNoRows() {
  rows_ = std::make_shared<const std::vector<services::FoundHandle>>();
  search_ = SearchState::kIdle;
  failure_.clear();
  taken_.reset();
  view_.ShowRows(rows_);
}

void ProcessHandlesController::Publish() {
  ProcessHandlesState state;
  state.process = wanted_.process;
  state.nt_paths = nt_paths_;
  state.search = search_;
  state.found = rows_->size();
  state.failure = failure_;
  state.taken = taken_;
  state.background_count = background_count();
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, rule.enabled(stopped()));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowState(published_);
  }
}

}  // namespace qi::controllers
