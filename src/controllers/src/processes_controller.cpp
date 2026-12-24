#include "qi/controllers/processes_controller.h"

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
#include "qi/common/process_key.h"
#include "qi/history/published.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/system_snapshot.h"
#include "system_figures.h"

namespace qi::controllers {
namespace {

using snapshot::ProcessColumn;
using snapshot::ProcessLayout;
using snapshot::ProcessOrder;
using snapshot::SortDirection;

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kWatch, kRefresh, kArrange };
constexpr std::size_t kOperationCount = 3;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = ProcessesController::EnablementInputs;

struct Rule {
  ProcessCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in ProcessCommand order.
constexpr std::array<Rule, kProcessCommandCount> kRules{{
    {.command = ProcessCommand::kRefreshNow,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.refreshing; }},
    {.command = ProcessCommand::kPauseUpdates,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kProcessTree,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kSort, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kCancel,
     .enabled = [](const Inputs& in) { return !in.stopped && in.refreshing; }},
    {.command = ProcessCommand::kFilter, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kPseudoRows,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kHeatmap, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kHighlights,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kColumns, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kColumnSets,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kInterval, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = ProcessCommand::kLowerPane,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per ProcessCommand, in order");

[[nodiscard]] ProcessOrder NextOrder(const ProcessOrder& order, ProcessColumn column) {
  const bool same = order.layout == ProcessLayout::kFlat && order.column == column;
  if (!same) {
    return {
        .layout = ProcessLayout::kFlat, .column = column, .direction = SortDirection::kAscending};
  }
  if (order.direction == SortDirection::kAscending) {
    return {
        .layout = ProcessLayout::kFlat, .column = column, .direction = SortDirection::kDescending};
  }
  if (column == ProcessColumn::kName) {
    return {};  // The Process header's third click: the tree.
  }
  return {.layout = ProcessLayout::kFlat, .column = column, .direction = SortDirection::kAscending};
}

}  // namespace

ProcessesController::ProcessesController(
    services::ProcessService& service, services::DotNetService& dot_net,
    services::FileFactsService& files, services::NetworkCountersService& counters,
    services::DiskCountersService& disk_counters, services::SettingsService& settings,
    SignaturesController& signatures, Notices& notices, ProcessesView& view,
    snapshot::PseudoRowNames names, std::wstring own_sid)
    : ControllerBase(kOperationCount),
      service_(service),
      settings_(settings),
      notices_(notices),
      view_(view),
      names_(std::move(names)),
      own_sid_(std::move(own_sid)),
      choice_(Normalized(settings.processes_view())),
      dot_net_(dot_net, [this] { RequestArrangement(services::Busy::kContinuous); }),
      signatures_(signatures),
      files_(files, [this](bool packed_changed) { OnFiles(packed_changed); }),
      traffic_(counters, services::CounterSubscriber::kProcessList,
               NoticeKind::kCountersUnavailable, notices, [this] { OnCounters(); }),
      disk_(disk_counters, services::CounterSubscriber::kProcessList,
            NoticeKind::kDiskCountersUnavailable, notices, [this] { OnCounters(); }) {
  FollowDotNet();
  FollowFiles();
}

ProcessesController::~ProcessesController() {
  if (!stopped()) {
    refresh_.Cancel();
    arrange_.Cancel();
    if (started_) {
      service_.StopWatching();
    }
  }
}

void ProcessesController::Start() {
  if (started_ || stopped()) {
    return;
  }
  started_ = true;
  service_.SetColumns(Requested(choice_));
  service_.Watch(NextGeneration(KindOf(Operation::kWatch)),
                 WhileAlive([this](std::uint64_t generation, const history::Latest& latest) {
                   OnAmbient(generation, latest);
                 }));
  FollowCounters();
  Publish();
}

void ProcessesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  refresh_.Cancel();
  refresh_ = services::Ticket();
  arrange_.Cancel();
  arrange_ = services::Ticket();
  queued_ = false;
  queued_busy_.Release();
  dot_net_.Stop();
  files_.Stop();
  traffic_.Stop();
  disk_.Stop();
  if (started_) {
    service_.StopWatching();
  }
  Publish();
}

void ProcessesController::RefreshNow() {
  if (!Enabled(ProcessCommand::kRefreshNow)) {
    return;
  }
  refresh_ = service_.RefreshNow(
      NextGeneration(KindOf(Operation::kRefresh)),
      Enter(KindOf(Operation::kRefresh), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<history::Latest> result) {
        OnRefreshed(generation, std::move(result));
      }));
  Publish();
}

void ProcessesController::TogglePause() {
  if (!Enabled(ProcessCommand::kPauseUpdates)) {
    return;
  }
  updates_ = updates_ == UpdateMode::kLive ? UpdateMode::kPaused : UpdateMode::kLive;
  toggling_ = true;
  traffic_.SetPaused(updates_ == UpdateMode::kPaused);
  disk_.SetPaused(updates_ == UpdateMode::kPaused);
  toggling_ = false;
  Offer(newest_, false);
  ArrangeNewRates();
  Publish();
}

void ProcessesController::ShowTree() {
  if (Enabled(ProcessCommand::kProcessTree) && choice_.order != ProcessOrder{}) {
    services::ProcessesViewChoice next = choice_;
    next.order = ProcessOrder{};
    Choose(std::move(next));
  }
}

void ProcessesController::SortBy(ProcessColumn column) {
  if (Enabled(ProcessCommand::kSort)) {
    services::ProcessesViewChoice next = choice_;
    next.order = NextOrder(choice_.order, column);
    Choose(std::move(next));
  }
}

void ProcessesController::TogglePseudoRows() {
  if (Enabled(ProcessCommand::kPseudoRows)) {
    services::ProcessesViewChoice next = choice_;
    next.show_pseudo_rows = !choice_.show_pseudo_rows;
    Choose(std::move(next));
  }
}

void ProcessesController::SetFilter(std::wstring filter) {
  if (!Enabled(ProcessCommand::kFilter) || filter == filter_) {
    return;
  }
  filter_ = std::move(filter);
  RequestArrangement(services::Busy::kBusy);
  Publish();
}

void ProcessesController::Cancel() {
  if (!Enabled(ProcessCommand::kCancel)) {
    return;
  }
  refresh_.Cancel();
  refresh_ = services::Ticket();
  // The canceled run's result, should it finish first, is dropped.
  static_cast<void>(NextGeneration(KindOf(Operation::kRefresh)));
  Publish();
}

void ProcessesController::Select(std::optional<ProcessKey> key) {
  if (stopped()) {
    return;
  }
  selection_ = key;
  Publish();
}

void ProcessesController::ShowOnScreen(std::vector<ProcessKey> processes) {
  if (!stopped()) {
    on_screen_ = processes;
    dot_net_.Show(shown_, std::move(processes));
    FollowFiles();
    Publish();
  }
}

void ProcessesController::FollowDotNet() {
  dot_net_.SetActive(visible_ && choice_.highlights.on(snapshot::HighlightCategory::kDotNet));
}

void ProcessesController::SetVisible(bool visible) {
  if (stopped()) {
    return;
  }
  visible_ = visible;
  FollowDotNet();
  FollowFiles();
  FollowCounters();
  if (visible_ && stale_) {
    // What joined or left while the tab was hidden did so more than one update ago.
    shown_.reset();
    marked_against_.reset();
    // Nor may the result of an arrangement still running be what the next one marks against.
    static_cast<void>(NextGeneration(KindOf(Operation::kArrange)));
    RequestArrangement(services::Busy::kContinuous);
  }
  Publish();  // A hidden tab reads no file.
}

void ProcessesController::OnAmbient(std::uint64_t generation, const history::Latest& latest) {
  if (!IsCurrent(KindOf(Operation::kWatch), generation)) {
    return;
  }
  Offer(latest, false);
}

void ProcessesController::OnRefreshed(std::uint64_t generation, Result<history::Latest> result) {
  if (stopped()) {
    return;
  }
  if (IsCurrent(KindOf(Operation::kRefresh), generation)) {
    refresh_ = services::Ticket();
    if (result) {
      Offer(*result, true);
    } else if (result.error().code() != services::kErrorCancelled) {
      notices_.Notify(NoticeKind::kRefreshFailed, result.error().ToString(), true);
    }
  }
  // The guard was released before this ran: the busy count and the enablement changed.
  Publish();
}

void ProcessesController::Offer(const history::Latest& latest, bool force) {
  if (latest.ticks > newest_.ticks) {
    newest_ = latest;
  }
  if ((force || updates_ == UpdateMode::kLive) && newest_.ticks > pair_.ticks) {
    pair_ = newest_;
    RequestArrangement(services::Busy::kContinuous);
    Publish();  // The pair's CPU and commit, also while the tab is hidden.
  }
}

void ProcessesController::RequestArrangement(services::Busy busy) {
  if (!pair_.processes) {
    return;  // The first pair takes the current choices.
  }
  if (!visible_) {
    stale_ = true;
    return;
  }
  const bool user_change = busy == services::Busy::kBusy;
  if (!arranging_) {
    StartArrangement(user_change ? Enter(KindOf(Operation::kArrange), busy)
                                 : services::BusyGuard());
    return;
  }
  queued_ = true;
  if (user_change) {
    if (!queued_busy_.held()) {
      queued_busy_ = Enter(KindOf(Operation::kArrange), busy);
    }
    // The result in flight has the old choices: dropped.
    static_cast<void>(NextGeneration(KindOf(Operation::kArrange)));
    arrange_.Cancel();
  }
}

void ProcessesController::StartArrangement(services::BusyGuard busy) {
  stale_ = false;
  arranged_rates_ = RatesShown();
  const std::uint64_t started = NextGeneration(KindOf(Operation::kArrange));
  const bool same_pair =
      pair_.processes == shown_;  // A choice on the rows shown keeps their marks.
  arrange_ = service_.Arrange(
      {.processes = pair_.processes,
       .order = choice_.order,
       .filter = filter_,
       .show_pseudo_rows = choice_.show_pseudo_rows,
       .names = names_,
       .previous = same_pair ? marked_against_ : shown_,
       .highlights = choice_.highlights,
       .own_sid = own_sid_,
       .dot_net = dot_net_.results(),
       .files = files_.facts(),
       .sort_files = SortFiles(),
       .heatmap = choice_.heatmap,
       .physical_bytes =
           pair_.system && pair_.system->memory ? pair_.system->memory->physical_total : 0,
       .traffic = TrafficShown(),
       .disk = disk_.table()},
      started, std::move(busy),
      WhileAlive([this](std::uint64_t generation,
                        Result<std::shared_ptr<const snapshot::ArrangedRows>> result) {
        OnArranged(generation, std::move(result));
      }));
  arranging_ = started;  // Last: after a throw the next request starts one.
}

void ProcessesController::OnArranged(std::uint64_t generation,
                                     Result<std::shared_ptr<const snapshot::ArrangedRows>> result) {
  if (stopped()) {
    return;
  }
  if (arranging_ != generation) {
    Publish();  // Its submission threw: nothing waits for it.
    return;
  }
  // A failed arrangement keeps the rows shown; the task wrapper logged it.
  const bool shows = IsCurrent(KindOf(Operation::kArrange), generation) && result && *result;
  arranging_.reset();
  arrange_ = services::Ticket();
  if (shows) {
    // Before the queued arrangement starts: it marks its rows against these.
    shown_ = (*result)->processes;
    marked_against_ = (*result)->previous;
    rows_rates_ = arranged_rates_;
  }
  if (std::exchange(queued_, false)) {
    services::BusyGuard busy = std::move(queued_busy_);
    if (visible_) {
      StartArrangement(std::move(busy));
    } else {
      stale_ = true;
    }
  }
  if (shows) {
    const std::shared_ptr<const snapshot::ArrangedRows>& rows = *result;
    if (selection_ && (!rows->processes || rows->processes->Find(*selection_) == nullptr)) {
      selection_.reset();
    }
    view_.ShowRows(rows);
  }
  // The guard was released before this ran.
  Publish();
}

ProcessesController::EnablementInputs ProcessesController::CurrentInputs() const {
  return Inputs{.stopped = stopped(),
                .refreshing = in_flight(KindOf(Operation::kRefresh)) > 0,
                .busy = busy_count()};
}

bool ProcessesController::Enabled(ProcessCommand command) const {
  return kRules.at(static_cast<std::size_t>(command)).enabled(CurrentInputs());
}

void ProcessesController::Publish() {
  const Inputs inputs = CurrentInputs();
  ProcessesState state;
  static_cast<services::ProcessesViewChoice&>(state) = choice_;
  state.filter = filter_;
  state.selection = selection_;
  state.snapshot = pair_.ticks;
  if (const snapshot::ProcessRow* selected =
          selection_ && pair_.processes ? pair_.processes->Find(*selection_) : nullptr) {
    state.selected_handles = selected->handle_count;
    state.selected_virtual_size = selected->virtual_size;
  }
  state.updates = updates_;
  if (pair_.system) {
    state.cpu = detail::CpuOf(*pair_.system);
    state.commit = detail::CommitOf(*pair_.system);
    state.memory = detail::MemoryOf(*pair_.system);
    state.disk = detail::DiskOf(*pair_.system);
    state.network = detail::NetworkOf(*pair_.system);
  }
  state.traffic = traffic_.state();
  state.disk_counters = disk_.state();
  state.traffic_in_rows = rows_rates_.traffic != 0 && rows_rates_.traffic == traffic_.session();
  state.disk_in_rows = rows_rates_.disk != 0 && rows_rates_.disk == disk_.session();
  state.files = files_.facts();
  state.files_left = files_.left();
  state.files_stopped = files_.stopped();
  state.checks_signatures = files_.checks_signatures();
  state.verify_signatures = signature_options_.verify;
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
