#include "qi/controllers/about_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kFacts, kLink };
constexpr std::size_t kOperationCount = 2;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = AboutController::EnablementInputs;

struct Rule {
  AboutCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in AboutCommand order. One About at a time.
constexpr std::array<Rule, kAboutCommandCount> kRules{{
    {.command = AboutCommand::kAbout,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.open; }},
    {.command = AboutCommand::kCopyDetails,
     .enabled = [](const Inputs& in) { return !in.stopped && in.open && in.has_facts; }},
    {.command = AboutCommand::kOpenLink,
     .enabled = [](const Inputs& in) { return !in.stopped && in.opening_link == 0; }},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per AboutCommand, in order");

}  // namespace

AboutController::AboutController(services::AboutService& service, AboutView& view, Notices& notices)
    : ControllerBase(kOperationCount), service_(service), view_(view), notices_(notices) {}

AboutController::~AboutController() {
  if (!stopped()) {
    facts_.Cancel();
    link_.Cancel();
  }
}

void AboutController::Start() {
  if (!stopped()) {
    Publish();
  }
}

void AboutController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  for (services::Ticket* ticket : {&facts_, &link_}) {
    ticket->Cancel();
    *ticket = services::Ticket();
  }
  Publish();
}

void AboutController::Open() {
  if (!Enabled(AboutCommand::kAbout)) {
    return;
  }
  open_ = true;
  has_facts_ = false;
  view_.OpenAbout();
  facts_ = service_.ReadAbout(
      NextGeneration(KindOf(Operation::kFacts)),
      Enter(KindOf(Operation::kFacts), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<services::AboutLines> lines) {
        OnFacts(generation, std::move(lines));
      }));
  Publish();
}

void AboutController::OpenLink() {
  if (!Enabled(AboutCommand::kOpenLink)) {
    return;
  }
  link_ =
      service_.OpenProjectPage(NextGeneration(KindOf(Operation::kLink)),
                               Enter(KindOf(Operation::kLink), services::Busy::kBusy),
                               WhileAlive([this](std::uint64_t generation, Result<void> opened) {
                                 OnLink(generation, std::move(opened));
                               }));
  Publish();
}

void AboutController::Closed() {
  if (stopped() || !open_) {
    return;
  }
  open_ = false;
  has_facts_ = false;
  facts_.Cancel();
  facts_ = services::Ticket();
  static_cast<void>(NextGeneration(KindOf(Operation::kFacts)));  // Drops a read in flight.
  Publish();
}

void AboutController::OnFacts(std::uint64_t generation, Result<services::AboutLines> lines) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kFacts), generation)) {
    facts_ = services::Ticket();
    if (lines && *lines) {
      has_facts_ = true;
      view_.ShowAboutFacts(*lines);
    } else if (!lines && lines.error().code() != services::kErrorCancelled) {
      notices_.Notify(NoticeKind::kAboutFailed, lines.error().ToString(), true);
    }
  }
  Publish();
}

void AboutController::OnLink(std::uint64_t generation, Result<void> opened) {
  if (stopped()) {
    return;  // Stop published last.
  }
  if (IsCurrent(KindOf(Operation::kLink), generation)) {
    link_ = services::Ticket();
    if (!opened && opened.error().code() != services::kErrorCancelled) {
      notices_.Notify(NoticeKind::kProjectPageFailed, opened.error().ToString(), true);
    }
  }
  Publish();
}

bool AboutController::Enabled(AboutCommand command) const {
  const Inputs inputs{.stopped = stopped(),
                      .open = open_,
                      .has_facts = has_facts_,
                      .opening_link = in_flight(KindOf(Operation::kLink))};
  return kRules.at(static_cast<std::size_t>(command)).enabled(inputs);
}

void AboutController::Publish() {
  AboutState next{
      .open = open_, .has_facts = has_facts_, .busy_count = busy_count(), .enablement = {}};
  for (std::size_t i = 0; i < kAboutCommandCount; ++i) {
    const auto command = static_cast<AboutCommand>(i);
    next.enablement.Set(command, Enabled(command));
  }
  if (next == published_) {
    return;
  }
  published_ = next;
  view_.ShowAboutState(published_);
}

}  // namespace qi::controllers
