#include "qi/controllers/symbols_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kTest, kClear, kOpenCache };
constexpr std::size_t kOperationCount = 3;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = SymbolsController::EnablementInputs;

struct Rule {
  SymbolsCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in SymbolsCommand order. Test and Clear Cache wait
// for each other: a Test can be writing into the cache, and Clear Cache can delete the PDB a Test
// found. Stop acts on the Test of this dialog, not on one a closed dialog left draining.
constexpr std::array<Rule, kSymbolsCommandCount> kRules{{
    {.command = SymbolsCommand::kOpen,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.open; }},
    {.command = SymbolsCommand::kTest,
     .enabled =
         [](const Inputs& in) {
           return !in.stopped && in.open && in.testing == 0 && in.clearing == 0;
         }},
    {.command = SymbolsCommand::kStopTest,
     .enabled = [](const Inputs& in) { return !in.stopped && in.test_live; }},
    {.command = SymbolsCommand::kClearCache,
     .enabled =
         [](const Inputs& in) {
           return !in.stopped && in.open && in.testing == 0 && in.clearing == 0;
         }},
    {.command = SymbolsCommand::kOpenCache,
     .enabled = [](const Inputs& in) { return !in.stopped && in.open && in.opening == 0; }},
    {.command = SymbolsCommand::kApply,
     .enabled = [](const Inputs& in) { return !in.stopped && in.open; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per SymbolsCommand, in order");

[[nodiscard]] SymbolsOutcome Failure(SymbolsOutcomeKind kind, const Error& error) {
  if (error.kind() == ErrorKind::kWin32 && error.code() == services::kErrorCacheNotCreated) {
    return {.kind = SymbolsOutcomeKind::kCacheNotCreated};
  }
  return {.kind = kind, .error = error.ToString()};
}

}  // namespace

SymbolsController::SymbolsController(services::SymbolService& service, SymbolsView& view,
                                     Notices& notices)
    : ControllerBase(kOperationCount), service_(service), view_(view), notices_(notices) {}

SymbolsController::~SymbolsController() {
  if (!stopped()) {
    test_.Cancel();
    clear_.Cancel();
    open_cache_.Cancel();
  }
}

void SymbolsController::Start() {
  if (!stopped()) {
    Publish();
  }
}

void SymbolsController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  for (services::Ticket* ticket : {&test_, &clear_, &open_cache_}) {
    ticket->Cancel();
    *ticket = services::Ticket();
  }
  Publish();
}

void SymbolsController::Open() {
  if (!Enabled(SymbolsCommand::kOpen)) {
    return;
  }
  open_ = true;
  outcome_ = {};
  view_.OpenSymbols(service_.choice(), service_.default_cache());
  Publish();
}

services::SymbolChoice SymbolsController::Normalized(const services::SymbolChoice& fields) const {
  constexpr std::wstring_view kSpace = L" \t";
  const auto trimmed = [kSpace](std::wstring_view text) {
    const std::size_t first = text.find_first_not_of(kSpace);
    return first == std::wstring_view::npos
               ? std::wstring()
               : std::wstring(text.substr(first, text.find_last_not_of(kSpace) - first + 1));
  };
  services::SymbolChoice choice{.server = trimmed(fields.server), .cache = trimmed(fields.cache)};
  if (choice.cache.empty()) {
    choice.cache = service_.default_cache();
  }
  return choice;
}

bool SymbolsController::Accepts(const services::SymbolChoice& choice) {
  if (const std::optional<services::SymbolChoiceProblem> problem =
          services::CheckSymbolChoice(choice)) {
    outcome_ = {.kind = SymbolsOutcomeKind::kRefused, .problem = problem};
    Publish();
    return false;
  }
  return true;
}

void SymbolsController::FieldsChanged() {
  if (!stopped() && open_ && outcome_.kind != SymbolsOutcomeKind::kTesting) {
    outcome_ = {};
    Publish();
  }
}

void SymbolsController::Test(const services::SymbolChoice& fields) {
  const services::SymbolChoice choice = Normalized(fields);
  if (!Enabled(SymbolsCommand::kTest) || !Accepts(choice)) {
    return;
  }
  outcome_ = {.kind = SymbolsOutcomeKind::kTesting};
  test_live_ = true;
  test_ = service_.Test(
      choice, NextGeneration(KindOf(Operation::kTest)),
      Enter(KindOf(Operation::kTest), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<services::SymbolTestResult> result) {
        OnTested(generation, std::move(result));
      }));
  Publish();
}

void SymbolsController::StopTest() {
  if (!Enabled(SymbolsCommand::kStopTest)) {
    return;
  }
  test_.Cancel();
}

void SymbolsController::ClearCache(const services::SymbolChoice& fields) {
  // The server field plays no part: only the cache folder is checked.
  const services::SymbolChoice choice{.server = {}, .cache = Normalized(fields).cache};
  if (!Enabled(SymbolsCommand::kClearCache) || !Accepts(choice)) {
    return;
  }
  clear_ = service_.ClearCache(
      choice.cache, NextGeneration(KindOf(Operation::kClear)),
      Enter(KindOf(Operation::kClear), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<services::SymbolCacheCleared> result) {
        OnCleared(generation, std::move(result));
      }));
  Publish();
}

void SymbolsController::OpenCache(const services::SymbolChoice& fields) {
  const services::SymbolChoice choice{.server = {}, .cache = Normalized(fields).cache};
  if (!Enabled(SymbolsCommand::kOpenCache) || !Accepts(choice)) {
    return;
  }
  open_cache_ =
      service_.OpenCache(choice.cache, NextGeneration(KindOf(Operation::kOpenCache)),
                         Enter(KindOf(Operation::kOpenCache), services::Busy::kBusy),
                         WhileAlive([this](std::uint64_t generation, Result<void> result) {
                           OnOpened(generation, std::move(result));
                         }));
  Publish();
}

std::optional<services::SymbolChoiceProblem> SymbolsController::Apply(
    const services::SymbolChoice& fields) {
  const services::SymbolChoice choice = Normalized(fields);
  if (!Enabled(SymbolsCommand::kApply)) {
    return std::nullopt;
  }
  if (!Accepts(choice)) {
    return outcome_.problem;
  }
  const bool first_server = service_.choice().server.empty() && !choice.server.empty();
  service_.Apply(choice);
  if (first_server) {
    notices_.Notify(NoticeKind::kSymbolServerSet, choice.server, false);
  }
  return std::nullopt;
}

void SymbolsController::Closed() {
  if (stopped() || !open_) {
    return;
  }
  open_ = false;
  outcome_ = {};
  test_.Cancel();
  test_ = services::Ticket();
  test_live_ = false;
  static_cast<void>(NextGeneration(KindOf(Operation::kTest)));  // Drops a result in flight.
  static_cast<void>(NextGeneration(KindOf(Operation::kClear)));
  static_cast<void>(NextGeneration(KindOf(Operation::kOpenCache)));
  Publish();
}

void SymbolsController::OnTested(std::uint64_t generation,
                                 Result<services::SymbolTestResult> result) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kTest), generation)) {
    test_ = services::Ticket();
    test_live_ = false;
    if (result) {
      outcome_ = {.kind = SymbolsOutcomeKind::kTested, .test = *std::move(result)};
    } else if (result.error().code() == services::kErrorCancelled) {
      outcome_ = {};
    } else {
      outcome_ = Failure(SymbolsOutcomeKind::kTestFailed, result.error());
    }
  }
  Publish();
}

void SymbolsController::OnCleared(std::uint64_t generation,
                                  Result<services::SymbolCacheCleared> result) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kClear), generation)) {
    clear_ = services::Ticket();
    if (result) {
      outcome_ = {.kind = SymbolsOutcomeKind::kCleared, .cleared = *result};
    } else if (result.error().code() != services::kErrorCancelled) {
      outcome_ = Failure(SymbolsOutcomeKind::kClearFailed, result.error());
    }
  }
  Publish();
}

void SymbolsController::OnOpened(std::uint64_t generation, Result<void> result) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kOpenCache), generation)) {
    open_cache_ = services::Ticket();
    if (!result && result.error().code() != services::kErrorCancelled) {
      outcome_ = Failure(SymbolsOutcomeKind::kOpenFailed, result.error());
    }
  }
  Publish();
}

bool SymbolsController::Enabled(SymbolsCommand command) const {
  const Inputs inputs{.stopped = stopped(),
                      .open = open_,
                      .testing = in_flight(KindOf(Operation::kTest)),
                      .test_live = test_live_,
                      .clearing = in_flight(KindOf(Operation::kClear)),
                      .opening = in_flight(KindOf(Operation::kOpenCache))};
  return kRules.at(static_cast<std::size_t>(command)).enabled(inputs);
}

void SymbolsController::Publish() {
  SymbolsState next{.open = open_,
                    .testing = test_live_,
                    .busy_count = busy_count(),
                    .outcome = outcome_,
                    .enablement = {}};
  for (std::size_t i = 0; i < kSymbolsCommandCount; ++i) {
    const auto command = static_cast<SymbolsCommand>(i);
    next.enablement.Set(command, Enabled(command));
  }
  if (next == published_) {
    return;
  }
  published_ = next;
  view_.ShowSymbolsState(published_);
}

}  // namespace qi::controllers
