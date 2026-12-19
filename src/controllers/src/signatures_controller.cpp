#include "qi/controllers/signatures_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/services/busy.h"
#include "qi/services/verdict_text.h"

namespace qi::controllers {
namespace {

// The one operation kind.
constexpr std::size_t kCheckKind = 0;
constexpr std::size_t kOperationCount = 1;

struct Inputs {
  bool stopped = false;
  bool checking = false;
};
struct Rule {
  SignatureCommand command;
  bool (*enabled)(const Inputs&);
};

// The enablement table: one rule per command, in SignatureCommand order.
constexpr std::array<Rule, kSignatureCommandCount> kRules{{
    {.command = SignatureCommand::kVerifySignatures,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = SignatureCommand::kCheckOnline,
     .enabled = [](const Inputs& in) { return !in.stopped; }},
    {.command = SignatureCommand::kVerifySignature,
     .enabled = [](const Inputs& in) { return !in.stopped && !in.checking; }},
    {.command = SignatureCommand::kCancel,
     .enabled = [](const Inputs& in) { return !in.stopped && in.checking; }},
}};

}  // namespace

SignaturesController::SignaturesController(services::FileFactsService& files,
                                           services::SettingsService& settings, Notices& notices,
                                           SignaturesView& view, services::VerdictWords words)
    : ControllerBase(kOperationCount),
      files_(files),
      settings_(settings),
      notices_(notices),
      view_(view),
      words_(std::move(words)),
      options_(settings.signature_options()) {}

SignaturesController::~SignaturesController() {
  if (!stopped()) {
    check_.Cancel();
  }
}

void SignaturesController::Start(std::function<void(const services::SignatureOptions&)> follow) {
  follow_ = std::move(follow);
  follow_(options_);
  Publish();
}

void SignaturesController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  check_.Cancel();
  check_ = services::Ticket();
  running_.reset();
  Publish();
}

void SignaturesController::ToggleVerify() {
  if (Enabled(SignatureCommand::kVerifySignatures)) {
    Choose({.verify = !options_.verify, .online = options_.online});
    if (options_.verify && options_.online) {
      notices_.Notify(NoticeKind::kSignaturesOnline, {}, false);
    }
  }
}

void SignaturesController::ToggleOnline() {
  if (Enabled(SignatureCommand::kCheckOnline)) {
    Choose({.verify = options_.verify, .online = !options_.online});
  }
}

void SignaturesController::Choose(const services::SignatureOptions& next) {
  // Saved before the choice is taken: a save that throws leaves the command to repeat.
  settings_.SaveSignatureOptions(next);
  const bool servers_off = options_.online && !next.online;
  options_ = next;
  if (servers_off && running_ && running_->online && !running_->canceled) {
    check_.Cancel();
    Running again = *std::move(running_);
    again.online = false;
    StartCheck(std::move(again));
  }
  if (follow_) {
    follow_(options_);
  }
  Publish();
}

bool SignaturesController::Verify(const services::CheckedFile& file, std::wstring name,
                                  Checked done) {
  if (!Enabled(SignatureCommand::kVerifySignature) || file.empty()) {
    return false;
  }
  ++check_number_;
  StartCheck(
      {.file = file, .name = std::move(name), .done = std::move(done), .online = options_.online});
  return true;
}

void SignaturesController::StartCheck(Running running) {
  running_ = std::move(running);
  const services::SignatureOptions used{.online = running_->online};
  check_ = files_.Verify(running_->file, used.mode(), NextGeneration(kCheckKind),
                         Enter(kCheckKind, services::Busy::kBusy),
                         WhileAlive([this](std::uint64_t generation,
                                           const Result<services::FileFactsPointer>& result) {
                           OnChecked(generation, result);
                         }));
  Publish();
}

void SignaturesController::OnChecked(std::uint64_t generation,
                                     const Result<services::FileFactsPointer>& result) {
  if (!IsCurrent(kCheckKind, generation)) {
    if (!stopped()) {
      Publish();  // A check started again: the old one's guard fell.
    }
    return;
  }
  check_ = services::Ticket();
  Running done = *std::exchange(running_, std::nullopt);
  const services::FileFactsPointer facts = result ? *result : nullptr;
  done.done(facts);
  if (facts && facts->signature) {
    notices_.Notify(NoticeKind::kSignature,
                    done.name + L": " + services::SignerText(*facts->signature, words_),
                    !enrich::SignerKnown(*facts->signature));
  } else if (!result && result.error().code() != services::kErrorCancelled) {
    notices_.Notify(NoticeKind::kSignatureFailed, result.error().ToString(), true);
  }
  Publish();  // The busy count fell.
}

void SignaturesController::Cancel() {
  if (Enabled(SignatureCommand::kCancel)) {
    check_.Cancel();
    if (running_) {
      running_->canceled = true;  // Its answer is still to come.
    }
  }
}

bool SignaturesController::Enabled(SignatureCommand command) const {
  return kRules.at(static_cast<std::size_t>(command))
      .enabled({.stopped = stopped(), .checking = in_flight(kCheckKind) > 0});
}

void SignaturesController::Publish() {
  SignaturesState state;
  state.options = options_;
  state.checking = in_flight(kCheckKind) > 0;
  state.check_number = check_number_;
  state.busy_count = busy_count();
  for (const Rule& rule : kRules) {
    state.enablement.Set(rule.command, Enabled(rule.command));
  }
  if (state != published_) {
    published_ = state;
    view_.ShowSignaturesState(published_);
  }
}

}  // namespace qi::controllers
