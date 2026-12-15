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
#include "qi/controllers/selection_query.h"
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
  selection_.Stop();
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
  const SelectionQuery::Followed followed =
      selection_.Follow({.process = process, .snapshot = snapshot, .mark = handle_count});
  if (followed == SelectionQuery::Followed::kNothing) {
    return;
  }
  if (followed == SelectionQuery::Followed::kOtherProcess) {
    ticket_.Cancel();
    ticket_ = services::Ticket();
    static_cast<void>(NextGeneration(kQueryKind));
    ShowNoRows();
  }
  Update();
  Publish();
}

void ProcessHandlesController::SetVisible(bool visible) {
  if (stopped() || !selection_.SetVisible(visible)) {
    return;
  }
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
  if (stopped()) {
    return;
  }
  if (const std::optional<ProcessKey> due = selection_.Due()) {
    StartQuery(*due);
  }
}

void ProcessHandlesController::StartQuery(const ProcessKey& process) {
  selection_.Starting();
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
  selection_.Started();
}

void ProcessHandlesController::OnBatch(std::uint64_t generation,
                                       const services::HandleBatch& batch) {
  const std::optional<ProcessKey> process = selection_.queried();
  if (!IsCurrent(kQueryKind, generation) || !process) {
    return;
  }
  for (const services::FoundHandle& row : batch.rows) {
    if (SameProcess(row.process, *process)) {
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
  selection_.Ended();
  if (result) {
    search_ = SearchState::kDone;
    taken_ = result->taken;
    rows_ = std::move(arriving_);
    view_.ShowRows(rows_);
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
    selection_.Forget();  // Not shown: due again, for Update below.
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  arriving_.reset();
  Update();  // A canceled query starts again at once.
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
  state.process = selection_.process();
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
