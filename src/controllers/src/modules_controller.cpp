#include "qi/controllers/modules_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

constexpr std::size_t kSearchKind = 0;
constexpr std::size_t kOperationCount = 1;

using Inputs = ModulesController::EnablementInputs;

struct Rule {
  ModuleCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in ModuleCommand order.
constexpr std::array<Rule, kModuleCommandCount> kRules{{
    {.command = ModuleCommand::kSearch,
     .enabled = [](const Inputs& in) { return !in.stopped && in.pattern_valid; }},
    {.command = ModuleCommand::kCancel,
     .enabled = [](const Inputs& in) { return !in.stopped && in.searching; }},
    {.command = ModuleCommand::kPattern, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kRegex, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kNtPaths, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kProcess, .enabled = [](const Inputs& in) { return !in.stopped; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per ModuleCommand, in order");

}  // namespace

ModulesController::ModulesController(services::ModuleService& service, ModulesView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

ModulesController::~ModulesController() {
  if (!stopped()) {
    ticket_.Cancel();
  }
}

void ModulesController::Start() { Publish(); }

void ModulesController::Stop() {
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

void ModulesController::Search() {
  if (!Enabled(ModuleCommand::kSearch)) {
    return;
  }
  ticket_.Cancel();
  const std::uint64_t generation = NextGeneration(kSearchKind);
  search_ = SearchState::kSearching;
  failure_.clear();
  ticket_ = service_.Search(query_, generation, Enter(kSearchKind, services::Busy::kBusy),
                            WhileAlive([this](std::uint64_t done_generation,
                                              Result<services::ModuleSearchResult> result) {
                              OnDone(done_generation, std::move(result));
                            }));
  Publish();
}

void ModulesController::Cancel() {
  if (Enabled(ModuleCommand::kCancel)) {
    ticket_.Cancel();
  }
}

void ModulesController::SetPattern(std::wstring pattern) {
  if (!Enabled(ModuleCommand::kPattern)) {
    return;
  }
  query_.pattern = std::move(pattern);
  CheckPattern();
  Publish();
}

void ModulesController::SetRegex(bool regex) {
  if (!Enabled(ModuleCommand::kRegex)) {
    return;
  }
  query_.regex = regex;
  CheckPattern();
  Publish();
}

void ModulesController::SetNtPaths(bool nt_paths) {
  if (!Enabled(ModuleCommand::kNtPaths)) {
    return;
  }
  nt_paths_ = nt_paths;
  Publish();
}

void ModulesController::SetProcess(std::optional<std::uint32_t> pid, std::wstring name) {
  if (!Enabled(ModuleCommand::kProcess)) {
    return;
  }
  query_.pid = pid;
  query_.process = std::move(name);
  Publish();
}

void ModulesController::OnDone(std::uint64_t generation,
                               Result<services::ModuleSearchResult> result) {
  if (!IsCurrent(kSearchKind, generation)) {
    return;
  }
  ticket_ = services::Ticket();
  if (!result) {
    search_ = result.error().code() == services::kErrorCancelled ? SearchState::kCanceled
                                                                 : SearchState::kFailed;
    failure_ = search_ == SearchState::kFailed ? result.error().ToString() : std::wstring();
    Publish();
    return;
  }
  search_ = SearchState::kDone;
  rows_ = std::move(result->rows);
  processes_ = result->processes;
  failures_ = std::move(result->failures);
  taken_ = result->taken;
  view_.ShowRows(rows_);
  Publish();
}

void ModulesController::CheckPattern() {
  pattern_error_ = service_.CheckPattern(query_.pattern, query_.regex);
}

bool ModulesController::Enabled(ModuleCommand command) const {
  return kRules.at(static_cast<std::size_t>(command)).enabled(CurrentInputs());
}

ModulesController::EnablementInputs ModulesController::CurrentInputs() const {
  return EnablementInputs{.stopped = stopped(),
                          .searching = search_ == SearchState::kSearching,
                          .pattern_valid = !pattern_error_};
}

void ModulesController::Publish() {
  const Inputs inputs = CurrentInputs();
  ModulesState state;
  state.query = query_;
  state.nt_paths = nt_paths_;
  state.pattern_error = pattern_error_;
  state.search = search_;
  state.found = rows_ ? rows_->size() : 0;
  state.processes = processes_;
  state.failures = failures_;
  state.failure = failure_;
  state.taken = taken_;
  state.busy_count = busy_count();
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, rule.enabled(inputs));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowState(published_);
  }
}

}  // namespace qi::controllers
