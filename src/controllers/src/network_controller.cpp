#include "qi/controllers/network_controller.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/enrich/address_name.h"
#include "qi/services/busy.h"
#include "qi/services/network_service.h"
#include "qi/services/operation.h"
#include "qi/snapshot/endpoint_snapshot.h"

namespace qi::controllers {
namespace {

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kWatch, kRefresh, kArrange, kResolve };
constexpr std::size_t kOperationCount = 4;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = NetworkController::EnablementInputs;

struct Rule {
  NetworkCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in NetworkCommand order.
constexpr std::array<Rule, kNetworkCommandCount> kRules{{
    {.command = NetworkCommand::kRefreshNow,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.refreshing; }},
    {.command = NetworkCommand::kCancel,
     .enabled = [](const Inputs& in) { return !in.stopped && in.refreshing; }},
    {.command = NetworkCommand::kFilter, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = NetworkCommand::kResolve, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = NetworkCommand::kColumns, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = NetworkCommand::kSort, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = NetworkCommand::kColumnSets, .enabled = [](const Inputs& /*in*/) { return false; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per NetworkCommand, in order");

}  // namespace

NetworkController::NetworkController(services::NetworkService& service,
                                     services::NetworkCountersService& counters, NetworkView& view,
                                     Notices& notices, services::NetworkChoices& choices,
                                     std::chrono::milliseconds interval,
                                     const services::NetworkViewChoice& choice, LookupScope scope)
    : ControllerBase(kOperationCount),
      service_(service),
      view_(view),
      notices_(notices),
      choices_(choices),
      interval_(interval),
      resolve_(choice.resolve),
      columns_(choice.columns),
      order_(choice.order),
      scope_(scope),
      counters_(counters, services::CounterSubscriber::kNetworkList,
                NoticeKind::kCountersUnavailable, notices, [this] { OnCounters(); }) {}

NetworkController::~NetworkController() {
  if (!stopped()) {
    refresh_.Cancel();
    arrange_.Cancel();
    resolve_ticket_.Cancel();
    if (started_ && visible_) {
      service_.StopWatching();
    }
  }
}

void NetworkController::Start() {
  if (started_ || stopped()) {
    return;
  }
  started_ = true;
  if (visible_) {
    StartWatch();
    counters_.Show(interval_);
  }
  Publish();
}

void NetworkController::Stop() {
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
  resolve_ticket_.Cancel();
  resolve_ticket_ = services::Ticket();
  resolving_.reset();
  if (started_ && visible_) {
    service_.StopWatching();
  }
  counters_.Stop();
  Publish();
}

void NetworkController::RefreshNow() {
  if (!Enabled(NetworkCommand::kRefreshNow)) {
    return;
  }
  failure_.clear();
  refresh_ = service_.Take(NextGeneration(KindOf(Operation::kRefresh)),
                           Enter(KindOf(Operation::kRefresh), services::Busy::kBusy),
                           WhileAlive([this](std::uint64_t generation, Result<Snapshot> result) {
                             OnTaken(generation, std::move(result));
                           }));
  Publish();
}

void NetworkController::Cancel() {
  if (!Enabled(NetworkCommand::kCancel)) {
    return;
  }
  CancelRefresh();
  Publish();
}

void NetworkController::CancelRefresh() {
  refresh_.Cancel();
  refresh_ = services::Ticket();
  // The canceled snapshot's result, should it finish first, is dropped.
  static_cast<void>(NextGeneration(KindOf(Operation::kRefresh)));
}

void NetworkController::SetFilter(services::NetworkFilter filter) {
  if (!Enabled(NetworkCommand::kFilter) || filter == filter_) {
    return;
  }
  filter_ = std::move(filter);
  if (!pair_) {
    // Shown again while paused: the newest snapshot, unmarked, since `shown_` is null.
    pair_ = newest_;
  }
  RequestArrangement(services::Busy::kBusy);
  Publish();
}

void NetworkController::SetInterval(std::chrono::milliseconds interval) {
  if (stopped() || interval == interval_) {
    return;
  }
  interval_ = interval;
  if (started_ && visible_) {
    StartWatch();
    counters_.SetInterval(interval_);
  }
}

void NetworkController::SetVisible(bool visible) {
  if (stopped() || visible == visible_) {
    return;
  }
  visible_ = visible;
  if (!started_) {
    Publish();
    return;
  }
  // An arrangement in flight or queued is dropped either way: a hidden list applies no rows.
  queued_ = false;
  queued_busy_.Release();
  static_cast<void>(NextGeneration(KindOf(Operation::kArrange)));
  arrange_.Cancel();  // Ends a busy arrangement, and with it the busy cursor.
  CancelRefresh();    // Its snapshot, read before the hide or the show, would be marked against.
  if (visible_) {
    // What changed while the list was hidden did so more than one update ago: nothing is marked
    // against what it showed then, and nothing is arranged before the next snapshot. A filter
    // change while paused arranges the newest snapshot.
    newest_.reset();
    pair_.reset();
    shown_.reset();
    marked_against_.reset();
    StartWatch();
    counters_.Show(interval_);
    RequestNames();  // The rows on screen, as the view last passed them.
  } else {
    StopWatch();
    CancelNames();
    counters_.Hide();
    OnCounters();
  }
  Publish();
}

void NetworkController::ShowOnScreen(std::vector<snapshot::IpAddress> addresses) {
  if (stopped()) {
    return;
  }
  on_screen_ = std::move(addresses);
  if (scope_ == LookupScope::kOnScreen) {
    RequestNames();
    Publish();
  }
}

void NetworkController::StartWatch() {
  service_.Watch(interval_, NextGeneration(KindOf(Operation::kWatch)),
                 WhileAlive([this](std::uint64_t generation, const Snapshot& snapshot) {
                   OnWatched(generation, snapshot);
                 }));
}

void NetworkController::StopWatch() {
  service_.StopWatching();
  static_cast<void>(NextGeneration(KindOf(Operation::kWatch)));
}

void NetworkController::OnWatched(std::uint64_t generation, const Snapshot& snapshot) {
  if (IsCurrent(KindOf(Operation::kWatch), generation)) {
    Offer(snapshot, false);
  }
}

void NetworkController::OnTaken(std::uint64_t generation, Result<Snapshot> result) {
  if (stopped()) {
    return;
  }
  if (IsCurrent(KindOf(Operation::kRefresh), generation)) {
    refresh_ = services::Ticket();
    if (result) {
      Offer(*result, true);
    } else if (result.error().code() != services::kErrorCancelled) {
      failure_ = result.error().ToString();
    }
  }
  // The guard was released before this ran: the busy count and the enablement changed.
  Publish();
}

void NetworkController::Offer(const Snapshot& snapshot, bool force) {
  if (snapshot && (!newest_ || snapshot->sequence > newest_->sequence)) {
    newest_ = snapshot;
  }
  // Hidden, only Refresh Now arranges (`qi network`): a resume there waits for the show.
  if ((force || (updates_ == UpdateMode::kLive && visible_)) && newest_ && newest_ != pair_) {
    pair_ = newest_;
    RequestArrangement(services::Busy::kContinuous);
  }
}

void NetworkController::RequestArrangement(services::Busy busy) {
  if (!pair_) {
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
    // The result in flight has the old filter: dropped.
    static_cast<void>(NextGeneration(KindOf(Operation::kArrange)));
    arrange_.Cancel();
  }
}

void NetworkController::StartArrangement(services::BusyGuard busy) {
  const std::uint64_t started = NextGeneration(KindOf(Operation::kArrange));
  // A filter change on the rows shown keeps their marks.
  const bool same_snapshot = pair_ == shown_;
  arrange_ = service_.Arrange(
      {.snapshot = pair_,
       .previous = same_snapshot ? marked_against_ : shown_,
       .filter = filter_,
       .order = order_,
       .counters = counters_shown_},
      started, std::move(busy),
      WhileAlive([this](std::uint64_t generation,
                        Result<std::shared_ptr<const services::NetworkRows>> result) {
        OnArranged(generation, std::move(result));
      }));
  arranging_ = started;  // Last: after a throw the next request starts one.
}

void NetworkController::OnArranged(std::uint64_t generation,
                                   Result<std::shared_ptr<const services::NetworkRows>> result) {
  if (stopped()) {
    return;
  }
  if (arranging_ != generation) {
    Publish();  // Its submission threw: nothing waits for it.
    return;
  }
  const bool current = IsCurrent(KindOf(Operation::kArrange), generation);
  const bool shows = current && result && *result;
  arranging_.reset();
  arrange_ = services::Ticket();
  if (current && !result && result.error().code() != services::kErrorCancelled) {
    failure_ = result.error().ToString();
  }
  if (shows) {
    // Before the queued arrangement starts: it marks its rows against these.
    rows_ = *result;
    shown_ = rows_->snapshot;
    marked_against_ = rows_->previous;
  }
  if (std::exchange(queued_, false)) {
    StartArrangement(std::move(queued_busy_));
  }
  if (shows) {
    view_.ShowRows(rows_);
    NoteFailures();
    RequestNames();
  }
  // The guard was released before this ran.
  Publish();
}

void NetworkController::RequestNames() {
  // A hidden list looks up nothing; `qi network` (all rows) has no list to hide.
  if (!resolve_ || stopped() || (scope_ == LookupScope::kOnScreen && !visible_)) {
    return;
  }
  std::vector<snapshot::IpAddress> wanted;
  const auto want = [this, &wanted](const snapshot::IpAddress& address) {
    if (!snapshot::IsLookedUp(address) || std::ranges::find(wanted, address) != wanted.end()) {
      return;
    }
    if (names_) {
      const auto known = names_->find(address);
      if (known != names_->end() && known->second.outcome != enrich::NameOutcome::kAbandoned) {
        return;
      }
    }
    wanted.push_back(address);
  };
  if (scope_ == LookupScope::kAllRows) {
    if (rows_) {
      for (const services::ShownEndpoint& shown : rows_->rows) {
        want(shown.row.remote_address);
      }
    }
  } else {
    std::ranges::for_each(on_screen_, want);
  }
  if (resolving_ && wanted == asked_) {
    return;
  }
  CancelNames();
  if (wanted.empty()) {
    return;
  }
  const std::uint64_t started = NextGeneration(KindOf(Operation::kResolve));
  asked_ = wanted;
  resolve_ticket_ = service_.Resolve(
      std::move(wanted), started,
      WhileAlive([this](std::uint64_t generation,
                        Result<std::shared_ptr<const services::AddressNameMap>> result) {
        OnResolved(generation, std::move(result));
      }));
  resolving_ = started;
}

void NetworkController::CancelNames() {
  if (!resolving_) {
    return;
  }
  resolve_ticket_.Cancel();
  resolve_ticket_ = services::Ticket();
  resolving_.reset();
  asked_.clear();
  static_cast<void>(NextGeneration(KindOf(Operation::kResolve)));
}

void NetworkController::OnResolved(std::uint64_t generation,
                                   Result<std::shared_ptr<const services::AddressNameMap>> result) {
  if (stopped() || resolving_ != generation ||
      !IsCurrent(KindOf(Operation::kResolve), generation)) {
    return;
  }
  resolving_.reset();
  asked_.clear();
  resolve_ticket_ = services::Ticket();
  if (result && *result) {
    auto merged = names_ ? std::make_shared<services::AddressNameMap>(*names_)
                         : std::make_shared<services::AddressNameMap>();
    for (const auto& [address, name] : **result) {
      merged->insert_or_assign(address, name);
    }
    names_ = std::move(merged);
    view_.ShowNames(names_);
  }
  Publish();
}

void NetworkController::OnCounters() {
  if (counters_.table() != counters_shown_) {
    counters_shown_ = counters_.table();
    view_.ShowCounters(counters_shown_);
  }
  Publish();
}

NetworkController::EnablementInputs NetworkController::CurrentInputs() const {
  return Inputs{.stopped = stopped(), .refreshing = in_flight(KindOf(Operation::kRefresh)) > 0};
}

bool NetworkController::Enabled(NetworkCommand command) const {
  return kRules.at(static_cast<std::size_t>(command)).enabled(CurrentInputs());
}

void NetworkController::Publish() {
  const Inputs inputs = CurrentInputs();
  NetworkState state;
  state.filter = filter_;
  state.resolve = resolve_;
  state.columns = columns_;
  state.order = order_;
  state.updates = updates_;
  state.visible = visible_;
  if (shown_) {
    state.snapshot = shown_->sequence;
    state.failures = shown_->failures;
    state.owners_failure = shown_->owners_failure ? shown_->owners_failure->ToString() : L"";
  }
  if (rows_) {
    state.endpoints = rows_->endpoints;
    state.added = rows_->added;
    state.changed = rows_->changed;
    state.closed = rows_->closed;
  }
  state.failure = failure_;
  state.resolving = resolving_.has_value();
  state.counters = counters_.state();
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
