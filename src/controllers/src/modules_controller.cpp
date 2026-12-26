#include "qi/controllers/modules_controller.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/controllers/handles_controller.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// Operation kinds: one generation and in-flight count each.
constexpr std::size_t kSearchKind = 0;
constexpr std::size_t kSortKind = 1;
constexpr std::size_t kTickKind = 2;
constexpr std::size_t kOperationCount = 3;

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
    {.command = ModuleCommand::kMappedViews,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kRelocatedOnly,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kVerify, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kUnverifiedOnly,
     .enabled = [](const Inputs& in) { return !in.stopped && in.verify; }},
    {.command = ModuleCommand::kNtPaths, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kProcess, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kRefresh,
     .enabled = [](const Inputs& in) { return !in.stopped && in.searched; }},
    {.command = ModuleCommand::kAutoRefresh,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kSort, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ModuleCommand::kCopyPath, .enabled = [](const Inputs& in) { return !in.stopped; }},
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

ModuleRowCommands CommandsOf(const services::FoundModule& row) {
  return {.copy_path = row.failure.empty() && !row.path.empty(),
          .open_file_location = row.failure.empty() && !row.file.empty(),
          .verify_signature = !services::FileOf(row).empty()};
}

ModulesController::ModulesController(services::ModuleService& service, ModulesView& view,
                                     services::ModuleQuery initial,
                                     SignaturesController* signatures)
    : ControllerBase(kOperationCount),
      service_(service),
      view_(view),
      signatures_(signatures),
      query_(std::move(initial)) {
  if (signatures_ != nullptr) {
    checked_.emplace(signatures_->files(), [this](bool /*packed_changed*/) { Publish(); });
  }
}

ModulesController::~ModulesController() {
  if (!stopped()) {
    ticket_.Cancel();
    sort_.Cancel();
    timer_.Cancel();
  }
}

void ModulesController::Start() { Publish(); }

void ModulesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  if (checked_) {
    checked_->Stop();
  }
  for (services::Ticket* ticket : {&ticket_, &sort_, &timer_}) {
    ticket->Cancel();
    *ticket = services::Ticket();
  }
  if (search_ == SearchState::kSearching) {
    search_ = SearchState::kCanceled;
  }
  Publish();
}

void ModulesController::Search() {
  if (Enabled(ModuleCommand::kSearch)) {
    StartSearch(query_, services::Busy::kBusy);
  }
}

void ModulesController::SearchFor(std::wstring pattern, bool regex) {
  if (!Enabled(ModuleCommand::kPattern) || !Enabled(ModuleCommand::kRegex)) {
    return;
  }
  query_.pattern = std::move(pattern);
  query_.regex = regex;
  CheckPattern();
  Search();   // Nothing for a refused pattern.
  Publish();  // Which then shows why.
}

void ModulesController::Refresh() {
  if (Enabled(ModuleCommand::kRefresh)) {
    StartSearch(searched_, services::Busy::kBusy);
  }
}

void ModulesController::StartSearch(const services::ModuleQuery& query, services::Busy busy) {
  ticket_.Cancel();
  background_ = busy == services::Busy::kContinuous;
  ++search_number_;
  const std::uint64_t generation = NextGeneration(kSearchKind);
  searching_ = WithCheck(query, busy);
  // A refresh takes System's views from a rundown up to one interval old; the user's search does
  // not.
  searching_.views_reuse =
      background_ ? std::chrono::milliseconds(auto_refresh_) : std::chrono::milliseconds{0};
  searching_order_ = order_;
  checks_ = {};
  search_ = SearchState::kSearching;
  failure_.clear();
  ticket_ = service_.Search(searching_, order_, generation, Enter(kSearchKind, busy),
                            WhileAlive([this](std::uint64_t reported_generation,
                                              const services::ModuleCheckProgress& checks) {
                              if (IsCurrent(kSearchKind, reported_generation)) {
                                checks_ = checks;
                                Publish();
                              }
                            }),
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

void ModulesController::SetMappedViews(bool mapped_views) {
  if (Enabled(ModuleCommand::kMappedViews)) {
    query_.mapped_views = mapped_views;
    Publish();
  }
}

void ModulesController::SetRelocatedOnly(bool relocated_only) {
  if (Enabled(ModuleCommand::kRelocatedOnly)) {
    query_.relocated_only = relocated_only;
    Publish();
  }
}

void ModulesController::SetNtPaths(bool nt_paths) {
  if (!Enabled(ModuleCommand::kNtPaths) || nt_paths == nt_paths_) {
    return;
  }
  nt_paths_ = nt_paths;
  if (order_ && order_->column == services::ModuleColumn::kPath) {
    order_->nt_paths = nt_paths_;
    RequestSort();
  }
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

void ModulesController::SetAutoRefresh(std::chrono::seconds interval) {
  if (!Enabled(ModuleCommand::kAutoRefresh) || interval == auto_refresh_ ||
      !std::ranges::contains(kAutoRefreshIntervals, interval)) {
    return;
  }
  auto_refresh_ = interval;
  RestartTimer();
  Publish();
}

void ModulesController::SortBy(services::ModuleColumn column) {
  if (!Enabled(ModuleCommand::kSort)) {
    return;
  }
  const bool same = order_ && order_->column == column;
  order_ = services::ModuleOrder{
      .column = column, .descending = same && !order_->descending, .nt_paths = nt_paths_};
  RequestSort();  // Also during a search, which leaves the rows shown as they are.
  Publish();
}

void ModulesController::SetVisible(bool visible) {
  if (stopped() || visible == visible_) {
    return;
  }
  visible_ = visible;
  if (checked_) {
    checked_->SetActive(visible_);
  }
  RestartTimer();
  if (!visible_ && background_ && search_ == SearchState::kSearching) {
    // An Auto-refresh stops with its view; the rows shown stay those of the last completed search.
    ticket_.Cancel();
    ticket_ = services::Ticket();
    static_cast<void>(NextGeneration(kSearchKind));
    search_ = SearchState::kDone;
    Publish();
  }
  if (visible_ && auto_refresh_.count() > 0) {
    RefreshInBackground();  // Rows as fresh as the interval promises.
  }
}

void ModulesController::RequestSort() {
  sort_.Cancel();
  sort_ = services::Ticket();
  const std::uint64_t generation = NextGeneration(kSortKind);
  if (!order_ || !rows_ || rows_->empty()) {
    return;
  }
  sort_ = service_.Sort(rows_, *order_, generation, Enter(kSortKind, services::Busy::kBusy),
                        WhileAlive([this](std::uint64_t sorted_generation,
                                          const Result<std::vector<std::uint32_t>>& result) {
                          OnSorted(sorted_generation, result);
                        }));
}

void ModulesController::OnSorted(std::uint64_t generation,
                                 const Result<std::vector<std::uint32_t>>& result) {
  if (IsCurrent(kSortKind, generation)) {
    sort_ = services::Ticket();
    if (result) {
      view_.ShowOrder(*result);
    }
  }
  Publish();  // The busy count fell.
}

void ModulesController::RestartTimer() {
  timer_.Cancel();
  timer_ = services::Ticket();
  const std::uint64_t generation = NextGeneration(kTickKind);
  if (stopped() || !visible_ || auto_refresh_.count() == 0) {
    return;
  }
  timer_ = service_.RunEvery(auto_refresh_, generation,
                             WhileAlive([this](std::uint64_t tick_generation) {
                               if (IsCurrent(kTickKind, tick_generation)) {
                                 RefreshInBackground();
                               }
                             }));
}

void ModulesController::RefreshInBackground() {
  if (rows_ && search_ != SearchState::kSearching) {
    StartSearch(searched_, services::Busy::kContinuous);
  }
}

void ModulesController::OnDone(std::uint64_t generation,
                               Result<services::ModuleSearchResult> result) {
  if (!IsCurrent(kSearchKind, generation)) {
    if (!stopped()) {
      Publish();  // The busy count fell.
    }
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
  if (order_ && order_ != searching_order_ && !result->rows->empty()) {
    SortArrived(*std::move(result));
    return;
  }
  search_ = SearchState::kDone;
  searched_ = searching_;
  std::shared_ptr<const std::vector<services::FoundModule>> old =
      std::exchange(rows_, std::move(result->rows));
  by_base_ = std::move(result->by_base);
  KeepChecked(searched_);
  found_ = result->modules;
  processes_ = result->processes;
  failures_ = std::move(result->failures);
  system_views_ = std::move(result->system_views);
  taken_ = result->taken;
  // In one step with their order, so the view keeps its place by one reading of the old rows. The
  // view drops its reference to those here.
  view_.ShowRows(rows_, result->order);
  if (old) {
    service_.Discard(std::move(old));
  }
  // Any sort in flight is of the old rows.
  sort_.Cancel();
  sort_ = services::Ticket();
  static_cast<void>(NextGeneration(kSortKind));
  Publish();
}

void ModulesController::SortArrived(services::ModuleSearchResult result) {
  searching_order_ = order_;
  const auto arrived = std::make_shared<services::ModuleSearchResult>(std::move(result));
  ticket_ =
      service_.Sort(arrived->rows, *order_, NextGeneration(kSearchKind),
                    Enter(kSearchKind, services::Busy::kBusy),
                    WhileAlive([this, arrived](std::uint64_t generation,
                                               const Result<std::vector<std::uint32_t>>& sorted) {
                      if (!sorted) {
                        OnDone(generation, std::unexpected(sorted.error()));
                        return;
                      }
                      arrived->order = *sorted;
                      OnDone(generation, std::move(*arrived));
                    }));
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
                          .pattern_valid = !pattern_error_,
                          .searched = rows_ != nullptr,
                          .verify = query_.check.has_value()};
}

void ModulesController::Publish() {
  const Inputs inputs = CurrentInputs();
  ModulesState state;
  state.query = query_;
  state.nt_paths = nt_paths_;
  state.pattern_error = pattern_error_;
  state.verify = query_.check.has_value();
  state.unverified_only = unverified_only_;
  state.checks = checks_;
  if (checked_) {
    state.checked = checked_->facts();
  }
  state.search = search_;
  state.search_number = search_number_;
  state.found = found_;
  state.processes = processes_;
  state.failures = failures_;
  state.system_views = system_views_;
  state.failure = failure_;
  state.taken = taken_;
  state.auto_refresh = auto_refresh_;
  state.order = order_;
  state.busy_count = busy_count();
  state.background_count = background_count();
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, rule.enabled(inputs));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowState(published_);
  }
}

}  // namespace qi::controllers
