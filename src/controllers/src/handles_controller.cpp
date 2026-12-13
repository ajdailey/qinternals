#include "qi/controllers/handles_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kSearchKind = 0;
constexpr std::size_t kOperationCount = 1;

using Inputs = HandlesController::EnablementInputs;

struct Rule {
  HandleCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in HandleCommand order.
constexpr std::array<Rule, kHandleCommandCount> kRules{{
    {.command = HandleCommand::kSearch,
     .enabled = [](const Inputs& in) { return !in.stopped && in.pattern_valid; }},
    {.command = HandleCommand::kCancel,
     .enabled = [](const Inputs& in) { return !in.stopped && in.searching; }},
    {.command = HandleCommand::kPattern, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kRegex, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kType, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kUnnamed, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kNtPaths, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kProcess, .enabled = [](const Inputs& in) { return !in.stopped; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per HandleCommand, in order");

}  // namespace

HandlesController::HandlesController(services::HandleService& service, HandlesView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

HandlesController::~HandlesController() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void HandlesController::Start() { Publish(); }

void HandlesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  ticket_.Cancel();
  ticket_ = services::Ticket();
  if (search_ == SearchState::kSearching) {
    search_ = SearchState::kCanceled;
  }
  Publish();
}

void HandlesController::Search() {
  if (!Enabled(HandleCommand::kSearch)) {
    return;
  }
  ticket_.Cancel();
  const std::uint64_t generation = NextGeneration(kSearchKind);
  rows_.clear();
  view_.ClearRows();
  search_ = SearchState::kSearching;
  done_ = 0;
  total_ = 0;
  pending_io_ = 0;
  failure_.clear();
  ticket_ = service_.Search(
      query_, generation, Enter(kSearchKind, services::Busy::kBusy),
      WhileAlive([this](std::uint64_t batch_generation, const services::HandleBatch& batch) {
        OnBatch(batch_generation, batch);
      }),
      WhileAlive(
          [this](std::uint64_t done_generation, Result<services::HandleSearchResult> result) {
            OnDone(done_generation, std::move(result));
          }));
  Publish();
}

void HandlesController::Cancel() {
  if (!Enabled(HandleCommand::kCancel)) {
    return;
  }
  ticket_.Cancel();
}

void HandlesController::SetPattern(std::wstring pattern) {
  if (!Enabled(HandleCommand::kPattern)) {
    return;
  }
  query_.pattern = std::move(pattern);
  CheckPattern();
  Publish();
}

void HandlesController::SetRegex(bool regex) {
  if (!Enabled(HandleCommand::kRegex)) {
    return;
  }
  query_.regex = regex;
  CheckPattern();
  Publish();
}

void HandlesController::SetType(std::wstring type) {
  if (!Enabled(HandleCommand::kType)) {
    return;
  }
  query_.type = std::move(type);
  Publish();
}

void HandlesController::SetUnnamed(bool unnamed) {
  if (!Enabled(HandleCommand::kUnnamed)) {
    return;
  }
  query_.unnamed = unnamed;
  Publish();
}

void HandlesController::SetNtPaths(bool nt_paths) {
  if (!Enabled(HandleCommand::kNtPaths)) {
    return;
  }
  nt_paths_ = nt_paths;
  Publish();
}

void HandlesController::SetProcess(std::optional<std::uint32_t> pid, std::wstring name) {
  if (!Enabled(HandleCommand::kProcess)) {
    return;
  }
  query_.pid = pid;
  query_.process = std::move(name);
  Publish();
}

void HandlesController::CheckPattern() {
  pattern_error_ = service_.CheckPattern(query_.pattern, query_.regex);
}

void HandlesController::OnBatch(std::uint64_t generation, const services::HandleBatch& batch) {
  if (!IsCurrent(kSearchKind, generation)) {
    return;
  }
  done_ = batch.done;
  total_ = batch.total;
  if (!batch.rows.empty()) {
    rows_.insert(rows_.end(), batch.rows.begin(), batch.rows.end());
    view_.AppendRows(batch.rows);
  }
  Publish();
}

void HandlesController::OnDone(std::uint64_t generation,
                               Result<services::HandleSearchResult> result) {
  if (!IsCurrent(kSearchKind, generation)) {
    Publish();  // The busy count fell.
    return;
  }
  ticket_ = services::Ticket();
  if (result) {
    search_ = SearchState::kDone;
    done_ = result->searched;
    total_ = result->searched;
    pending_io_ = result->pending_io;
    taken_ = result->taken;
    types_ = std::move(result->types);
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  Publish();
}

bool HandlesController::Enabled(HandleCommand command) const {
  return kRules.at(static_cast<std::size_t>(command)).enabled(CurrentInputs());
}

HandlesController::EnablementInputs HandlesController::CurrentInputs() const {
  return EnablementInputs{.stopped = stopped(),
                          .searching = search_ == SearchState::kSearching,
                          .pattern_valid = !pattern_error_,
                          .busy = busy_count()};
}

void HandlesController::Publish() {
  const Inputs inputs = CurrentInputs();
  HandlesState state;
  state.query = query_;
  state.nt_paths = nt_paths_;
  state.pattern_error = pattern_error_;
  state.search = search_;
  state.done = done_;
  state.total = total_;
  state.found = rows_.size();
  state.pending_io = pending_io_;
  state.failure = failure_;
  state.taken = taken_;
  state.types = types_;
  state.busy_count = inputs.busy;
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, rule.enabled(inputs));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowState(published_);
  }
}

}  // namespace qi::controllers
