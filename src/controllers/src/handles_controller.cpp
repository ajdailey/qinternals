#include "qi/controllers/handles_controller.h"

#include <algorithm>
#include <array>
#include <chrono>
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

// Operation kinds: one generation and in-flight count each.
constexpr std::size_t kSearchKind = 0;
constexpr std::size_t kSortKind = 1;
constexpr std::size_t kTickKind = 2;
constexpr std::size_t kOperationCount = 3;
// A completed result of at most this many rows gives back the room reserved for it: copying it on
// the controller thread is cheap (reasoned from the size, not measured).
constexpr std::size_t kShrinkRows = 8192;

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
    {.command = HandleCommand::kRefresh,
     .enabled = [](const Inputs& in) { return !in.stopped && in.searched; }},
    {.command = HandleCommand::kAutoRefresh,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kSort, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kCopyName, .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = HandleCommand::kFindInModules,
     .enabled = [](const Inputs& in) { return !in.stopped && in.pattern_valid; }},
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

// Appends `batch`'s rows. The first batch reserves room for every handle the search names, which
// bounds the rows, so no append moves them on the controller thread.
void Append(std::vector<services::FoundHandle>& rows, const services::HandleBatch& batch) {
  if (rows.capacity() < batch.total) {
    rows.reserve(std::max(batch.total, rows.size() + batch.rows.size()));
  }
  rows.insert(rows.end(), batch.rows.begin(), batch.rows.end());
}

void ShrinkSmall(std::vector<services::FoundHandle>& rows) {
  if (rows.size() <= kShrinkRows) {
    rows.shrink_to_fit();
  }
}

}  // namespace

HandlesController::HandlesController(services::HandleService& service, HandlesView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

HandlesController::~HandlesController() {
  if (!stopped()) {
    ticket_.Cancel();
    sort_.Cancel();
    timer_.Cancel();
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
  sort_.Cancel();
  sort_ = services::Ticket();
  timer_.Cancel();
  timer_ = services::Ticket();
  if (search_ == SearchState::kSearching) {
    search_ = SearchState::kCanceled;
  }
  Publish();
}

void HandlesController::Search() {
  if (Enabled(HandleCommand::kSearch)) {
    StartSearch(query_, services::Busy::kBusy);
  }
}

void HandlesController::Refresh() {
  if (Enabled(HandleCommand::kRefresh)) {
    StartSearch(searched_, services::Busy::kBusy);
  }
}

void HandlesController::StartSearch(const services::HandleQuery& query, services::Busy busy) {
  ticket_.Cancel();
  background_ = busy == services::Busy::kContinuous;
  if (!background_) {
    // The rows shown go: a sort of them, or of rows waiting for theirs, is dropped. A continuous
    // search leaves both alone.
    sort_.Cancel();
    static_cast<void>(NextGeneration(kSortKind));
    if (sorting_) {
      service_.Discard(std::move(sorting_));
    }
  }
  ++search_number_;
  const std::uint64_t generation = NextGeneration(kSearchKind);
  searched_ = query;
  searched_once_ = true;
  if (pending_) {
    service_.Discard(std::move(pending_));
  }
  if (background_) {
    pending_ = std::make_shared<std::vector<services::FoundHandle>>();
  } else {
    ReplaceRows(std::make_shared<std::vector<services::FoundHandle>>());
  }
  search_ = SearchState::kSearching;
  done_ = 0;
  total_ = 0;
  pending_io_ = 0;
  failure_.clear();
  ticket_ = service_.Search(
      query, generation, Enter(kSearchKind, busy),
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
  if (!Enabled(HandleCommand::kNtPaths) || nt_paths == nt_paths_) {
    return;
  }
  nt_paths_ = nt_paths;
  if (order_ && order_->column == services::HandleColumn::kName) {
    order_->nt_paths = nt_paths_;
    if (search_ != SearchState::kSearching || background_) {
      RequestSort(services::Busy::kBusy);
    }
  }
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

void HandlesController::SetAutoRefresh(std::chrono::seconds interval) {
  if (!Enabled(HandleCommand::kAutoRefresh) || interval == auto_refresh_ ||
      !std::ranges::contains(kAutoRefreshIntervals, interval)) {
    return;
  }
  auto_refresh_ = interval;
  RestartTimer();
  Publish();
}

void HandlesController::SortBy(services::HandleColumn column) {
  if (!Enabled(HandleCommand::kSort)) {
    return;
  }
  const bool same = order_ && order_->column == column;
  order_ = services::HandleOrder{
      .column = column, .descending = same && !order_->descending, .nt_paths = nt_paths_};
  // A continuous search leaves the rows shown as they are: they sort now.
  if (search_ != SearchState::kSearching || background_) {
    RequestSort(services::Busy::kBusy);
  }
  Publish();
}

void HandlesController::SetVisible(bool visible) {
  if (stopped() || visible == visible_) {
    return;
  }
  visible_ = visible;
  RestartTimer();
  if (!visible_ && background_ && search_ == SearchState::kSearching) {
    // An Auto-refresh stops with its view; the rows shown stay those of the last completed search.
    ticket_.Cancel();
    ticket_ = services::Ticket();
    static_cast<void>(NextGeneration(kSearchKind));
    service_.Discard(std::move(pending_));
    search_ = SearchState::kDone;
    Publish();
  }
  // Shown again: rows as fresh as the interval promises.
  if (visible_ && auto_refresh_.count() > 0 && searched_once_ &&
      search_ != SearchState::kSearching) {
    StartSearch(searched_, services::Busy::kContinuous);
  }
}

void HandlesController::RequestSort(services::Busy busy) {
  sort_.Cancel();
  const std::uint64_t generation = NextGeneration(kSortKind);
  // The rows an Auto-refresh brought, shown with their order once it arrives, or the rows shown.
  const std::shared_ptr<std::vector<services::FoundHandle>>& rows = sorting_ ? sorting_ : rows_;
  if (!order_ || rows->empty()) {
    sort_ = services::Ticket();
    if (sorting_) {
      ReplaceRows(std::move(sorting_));
    }
    return;
  }
  sort_ = service_.Sort(rows, *order_, generation, Enter(kSortKind, busy),
                        WhileAlive([this](std::uint64_t sorted_generation,
                                          Result<std::vector<std::uint32_t>> result) {
                          OnSorted(sorted_generation, std::move(result));
                        }));
}

void HandlesController::OnSorted(std::uint64_t generation,
                                 Result<std::vector<std::uint32_t>> result) {
  if (IsCurrent(kSortKind, generation)) {
    sort_ = services::Ticket();
    // Rows waiting for their order show now, in one step with it, or unsorted after a failure.
    if (sorting_) {
      ReplaceRows(std::move(sorting_), result ? *result : std::vector<std::uint32_t>());
    } else if (result) {
      view_.ShowOrder(*result);
    }
  }
  Publish();  // The busy count fell.
}

void HandlesController::RestartTimer() {
  timer_.Cancel();
  timer_ = services::Ticket();
  const std::uint64_t generation = NextGeneration(kTickKind);
  if (stopped() || !visible_ || auto_refresh_.count() == 0) {
    return;
  }
  timer_ = service_.RunEvery(
      auto_refresh_, generation,
      WhileAlive([this](std::uint64_t tick_generation) { OnTick(tick_generation); }));
}

void HandlesController::OnTick(std::uint64_t generation) {
  if (IsCurrent(kTickKind, generation) && visible_ && searched_once_ &&
      search_ != SearchState::kSearching) {
    StartSearch(searched_, services::Busy::kContinuous);
  }
}

void HandlesController::ReplaceRows(std::shared_ptr<std::vector<services::FoundHandle>> rows,
                                    const std::vector<std::uint32_t>& order) {
  std::shared_ptr<const std::vector<services::FoundHandle>> old = std::exchange(rows_, rows);
  view_.ShowRows(rows_, order);  // The view drops its reference to the old rows here.
  service_.Discard(std::move(old));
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
  Append(background_ ? *pending_ : *rows_, batch);
  if (!background_ && !batch.rows.empty()) {
    view_.ShowRows(rows_, {});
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
  std::shared_ptr<std::vector<services::FoundHandle>> arrived = std::move(pending_);
  if (result) {
    ShrinkSmall(background_ ? *arrived : *rows_);  // No sort reads them yet.
    search_ = SearchState::kDone;
    done_ = result->searched;
    total_ = result->searched;
    pending_io_ = result->pending_io;
    taken_ = result->taken;
    types_ = std::move(result->types);
    if (background_ && order_) {
      // Shown with their order (OnSorted): the list never shows them unsorted.
      if (sorting_) {
        service_.Discard(std::move(sorting_));
      }
      sorting_ = std::move(arrived);
      RequestSort(services::Busy::kContinuous);
    } else if (background_) {
      ReplaceRows(std::move(arrived));
    } else if (order_) {
      RequestSort(services::Busy::kBusy);
    }
  } else if (result.error().code() == services::kErrorCancelled) {
    search_ = SearchState::kCanceled;
  } else {
    search_ = SearchState::kFailed;
    failure_ = result.error().ToString();
  }
  if (arrived) {
    service_.Discard(std::move(arrived));  // A continuous search that failed or was canceled.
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
                          .searched = searched_once_,
                          .busy = busy_count()};
}

void HandlesController::Publish() {
  const Inputs inputs = CurrentInputs();
  HandlesState state;
  state.query = query_;
  state.nt_paths = nt_paths_;
  state.pattern_error = pattern_error_;
  state.search = search_;
  state.search_number = search_number_;
  state.done = done_;
  state.total = total_;
  state.found = rows_->size();
  state.pending_io = pending_io_;
  state.failure = failure_;
  state.taken = taken_;
  state.types = types_;
  state.auto_refresh = auto_refresh_;
  state.order = order_;
  state.busy_count = inputs.busy;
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
