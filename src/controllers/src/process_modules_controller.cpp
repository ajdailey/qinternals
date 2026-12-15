#include "qi/controllers/process_modules_controller.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/controllers/selection_query.h"
#include "qi/services/busy.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kQueryKind = 0;
constexpr std::size_t kOperationCount = 1;

struct Rule {
  ProcessModuleCommand command;
  bool (*enabled)(bool stopped);
};

// The enablement table: one rule per command, in ProcessModuleCommand order.
constexpr std::array<Rule, kProcessModuleCommandCount> kRules{{
    {.command = ProcessModuleCommand::kCopyPath, .enabled = [](bool stopped) { return !stopped; }},
}};

}  // namespace

ProcessModulesController::ProcessModulesController(services::ModuleService& service,
                                                   ProcessModulesView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

ProcessModulesController::~ProcessModulesController() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void ProcessModulesController::Start() { Publish(); }

void ProcessModulesController::Stop() {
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

void ProcessModulesController::Follow(std::optional<ProcessKey> process, std::uint64_t snapshot,
                                      std::optional<std::uint64_t> virtual_size) {
  if (stopped()) {
    return;
  }
  const SelectionQuery::Followed followed = selection_.Follow(
      {.process = process, .snapshot = snapshot, .mark = virtual_size.value_or(snapshot)});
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

void ProcessModulesController::SetVisible(bool visible) {
  if (stopped() || !selection_.SetVisible(visible)) {
    return;
  }
  Update();
  Publish();
}

void ProcessModulesController::SetNtPaths(bool nt_paths) {
  if (stopped()) {
    return;
  }
  nt_paths_ = nt_paths;
  Publish();
}

void ProcessModulesController::Update() {
  if (stopped()) {
    return;
  }
  if (const std::optional<ProcessKey> due = selection_.Due()) {
    StartQuery(*due);
  }
}

void ProcessModulesController::StartQuery(const ProcessKey& process) {
  selection_.Starting();
  search_ = SearchState::kSearching;
  failure_.clear();
  const std::uint64_t generation = NextGeneration(kQueryKind);
  ticket_ =
      service_.Search(services::ModuleQuery{.pattern = {},
                                            .regex = false,
                                            .pid = process.pid,
                                            .process = {},
                                            .mapped_views = true,
                                            .relocated_only = false,
                                            .failed_processes = true},
                      std::nullopt, generation, Enter(kQueryKind, services::Busy::kContinuous),
                      WhileAlive([this](std::uint64_t done_generation,
                                        Result<services::ModuleSearchResult> result) {
                        OnDone(done_generation, std::move(result));
                      }));
  selection_.Started();
}

void ProcessModulesController::OnDone(std::uint64_t generation,
                                      Result<services::ModuleSearchResult> result) {
  if (!IsCurrent(kQueryKind, generation)) {
    Publish();  // The background count fell.
    return;
  }
  ticket_ = services::Ticket();
  selection_.Ended();
  if (result) {
    search_ = SearchState::kDone;
    taken_ = result->taken;
    // One PID is one process in a module snapshot: a reuse leaves every row out.
    const std::optional<ProcessKey> process = selection_.queried();
    const bool reused = process && std::ranges::any_of(*result->rows, [&process](const auto& row) {
                          return !SameProcess(row.row.process, *process);
                        });
    found_ = reused ? 0 : result->modules;
    view_.ShowRows(reused ? std::make_shared<const std::vector<services::FoundModule>>()
                          : result->rows);
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
    selection_.Forget();  // Not shown: due again, for Update below.
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  Update();  // A canceled query starts again at once.
  Publish();
}

void ProcessModulesController::ShowNoRows() {
  found_ = 0;
  search_ = SearchState::kIdle;
  failure_.clear();
  taken_.reset();
  view_.ShowRows(std::make_shared<const std::vector<services::FoundModule>>());
}

void ProcessModulesController::Publish() {
  ProcessModulesState state;
  state.process = selection_.process();
  state.nt_paths = nt_paths_;
  state.search = search_;
  state.found = found_;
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
