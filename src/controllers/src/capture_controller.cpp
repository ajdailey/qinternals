#include "qi/controllers/capture_controller.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {
namespace {

using services::CaptureStatus;

// Operation kinds: one generation and in-flight count each.
enum class Operation : std::uint8_t { kStart, kStop, kExport, kLoad, kRunning };
constexpr std::size_t kOperationCount = 5;

[[nodiscard]] constexpr std::size_t KindOf(Operation operation) noexcept {
  return static_cast<std::size_t>(operation);
}

using Inputs = CaptureController::EnablementInputs;

// No start, no stop and no load in flight.
[[nodiscard]] constexpr bool Settled(const Inputs& in) noexcept {
  return !in.stopped && in.starting == 0 && in.stopping == 0 && in.loading == 0;
}

struct Rule {
  CaptureCommand command;
  bool (*enabled)(const Inputs&);
};

// Whether another capture can take the place of this one.
[[nodiscard]] constexpr bool CanReplace(const Inputs& in) noexcept {
  return Settled(in) && in.status == CaptureStatus::kStopped;
}

// The enablement table: one rule per command, in CaptureCommand order.
constexpr std::array<Rule, kCaptureCommandCount> kRules{{
    {.command = CaptureCommand::kStart, .enabled = &CanReplace},
    {.command = CaptureCommand::kStop,
     .enabled =
         [](const Inputs& in) {
           return (Settled(in) && in.status != CaptureStatus::kStopped) ||
                  (!in.stopped && in.starting > 0 && !in.canceling);
         }},
    {.command = CaptureCommand::kClear,
     .enabled = [](const Inputs& in) { return Settled(in) && in.captured; }},
    {.command = CaptureCommand::kExport,
     .enabled =
         [](const Inputs& in) {
           return Settled(in) && in.captured && !in.clearing && in.exporting == 0;
         }},
    {.command = CaptureCommand::kLoad, .enabled = &CanReplace},
}};

[[nodiscard]] consteval bool RulesFollowTheCommands() {
  for (std::size_t i = 0; i < kRules.size(); ++i) {
    if (static_cast<std::size_t>(kRules.at(i).command) != i) {
      return false;
    }
  }
  return true;
}
static_assert(RulesFollowTheCommands(), "one rule per CaptureCommand, in order");

[[nodiscard]] CaptureFailure FailureOf(const Error& error) {
  return {.code = error.code(), .text = error.ToString()};
}

}  // namespace

CaptureController::CaptureController(services::CaptureService& service, CaptureView& view)
    : ControllerBase(kOperationCount), service_(service), view_(view) {}

CaptureController::~CaptureController() {
  if (!stopped()) {
    start_ticket_.Cancel();
    export_ticket_.Cancel();
    load_ticket_.Cancel();
  }
}

void CaptureController::Start() {
  if (!stopped()) {
    Publish();
  }
}

void CaptureController::Stop() {
  if (stopped()) {
    return;
  }
  MarkStopped();
  for (services::Ticket* ticket : {&start_ticket_, &export_ticket_, &load_ticket_}) {
    ticket->Cancel();
    *ticket = services::Ticket();
  }
  running_.Release();
  Publish();
}

void CaptureController::StartCapture(services::CaptureStart start) {
  if (!Enabled(CaptureCommand::kStart)) {
    return;
  }
  failure_ = {};
  canceling_ = false;
  ended_ = false;
  update_ = {};
  start_ticket_ = service_.Start(
      std::move(start), NextGeneration(KindOf(Operation::kStart)),
      Enter(KindOf(Operation::kStart), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, const services::CaptureUpdate& update) {
        OnUpdate(generation, update);
      }),
      WhileAlive([this](std::uint64_t generation, Result<services::CaptureUpdate> result) {
        OnStarted(generation, std::move(result));
      }));
  Publish();
}

void CaptureController::StopCapture() {
  if (!Enabled(CaptureCommand::kStop)) {
    return;
  }
  if (in_flight(KindOf(Operation::kStart)) > 0) {
    canceling_ = true;
    start_ticket_.Cancel();
  } else {
    IssueStop(services::Busy::kBusy);
  }
  Publish();
}

void CaptureController::ClearCapture() {
  if (!Enabled(CaptureCommand::kClear)) {
    return;
  }
  update_ = service_.Clear();
  Publish();
}

void CaptureController::ExportCapture(std::wstring path) {
  if (!Enabled(CaptureCommand::kExport)) {
    return;
  }
  export_ = {.status = ExportStatus::kWriting, .path = path};
  export_ticket_ = service_.Export(
      std::move(path), NextGeneration(KindOf(Operation::kExport)),
      Enter(KindOf(Operation::kExport), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, const services::ExportProgress& progress) {
        OnProgress(generation, progress);
      }),
      WhileAlive([this](std::uint64_t generation, Result<services::ExportedFile> result) {
        OnExported(generation, std::move(result));
      }));
  Publish();
}

void CaptureController::CancelExport() { export_ticket_.Cancel(); }

void CaptureController::LoadCapture(services::CaptureLoad load) {
  if (!Enabled(CaptureCommand::kLoad)) {
    return;
  }
  failure_ = {};
  load_ticket_ = service_.Load(
      std::move(load), NextGeneration(KindOf(Operation::kLoad)),
      Enter(KindOf(Operation::kLoad), services::Busy::kBusy),
      WhileAlive([this](std::uint64_t generation, Result<services::CaptureUpdate> result) {
        OnLoaded(generation, std::move(result));
      }));
  Publish();
}

void CaptureController::CancelLoad() { load_ticket_.Cancel(); }

void CaptureController::OnUpdate(std::uint64_t generation, const services::CaptureUpdate& update) {
  if (!IsCurrent(KindOf(Operation::kStart), generation)) {
    return;
  }
  update_ = update;
  StopIfEnded();
  Publish();
}

void CaptureController::OnStarted(std::uint64_t generation,
                                  Result<services::CaptureUpdate> result) {
  if (!IsCurrent(KindOf(Operation::kStart), generation)) {
    return;
  }
  start_ticket_ = services::Ticket();
  const bool canceled = std::exchange(canceling_, false);
  if (result) {
    captured_ = true;
    update_ = *std::move(result);
    running_ = Enter(KindOf(Operation::kRunning), services::Busy::kContinuous);
    if (canceled) {
      IssueStop(services::Busy::kBusy);
    } else {
      StopIfEnded();
    }
  } else {
    update_ = service_.Current();
    if (!canceled) {
      failure_ = FailureOf(result.error());
    }
  }
  Publish();
}

void CaptureController::OnStopped(std::uint64_t generation,
                                  Result<services::CaptureUpdate> result) {
  if (!IsCurrent(KindOf(Operation::kStop), generation)) {
    return;
  }
  bool running = false;
  if (result) {
    update_ = *std::move(result);
  } else {
    update_ = service_.Current();
    failure_ = FailureOf(result.error());
    running = update_.status == CaptureStatus::kRunning;
  }
  if (!running) {
    running_.Release();
  }
  Publish();
}

void CaptureController::OnProgress(std::uint64_t generation,
                                   const services::ExportProgress& progress) {
  if (!IsCurrent(KindOf(Operation::kExport), generation)) {
    return;
  }
  export_.progress = progress;
  Publish();
}

void CaptureController::OnExported(std::uint64_t generation,
                                   Result<services::ExportedFile> result) {
  if (!IsCurrent(KindOf(Operation::kExport), generation)) {
    return;
  }
  export_ticket_ = services::Ticket();
  if (result) {
    export_.status = ExportStatus::kWritten;
    export_.progress = {.written = result->rows, .total = result->rows};
    export_.path = std::move(result->path);
    export_.held = result->held;
  } else if (result.error().code() == services::kErrorCancelled) {
    export_.status = ExportStatus::kCanceled;
  } else {
    export_.status = ExportStatus::kFailed;
    export_.failure = FailureOf(result.error());
  }
  Publish();
}

void CaptureController::OnLoaded(std::uint64_t generation, Result<services::CaptureUpdate> result) {
  if (!IsCurrent(KindOf(Operation::kLoad), generation)) {
    return;
  }
  load_ticket_ = services::Ticket();
  if (result) {
    captured_ = true;
    ended_ = false;
    update_ = *std::move(result);
  } else {
    update_.file_refused = service_.Current().file_refused;
    if (result.error().code() != services::kErrorCancelled) {
      failure_ = FailureOf(result.error());
    }
  }
  Publish();
}

void CaptureController::StopIfEnded() {
  if (update_.status != CaptureStatus::kEnded || ended_ ||
      in_flight(KindOf(Operation::kStart)) > 0 || in_flight(KindOf(Operation::kStop)) > 0) {
    return;
  }
  ended_ = true;
  IssueStop(services::Busy::kContinuous);
}

void CaptureController::IssueStop(services::Busy busy) {
  service_.Stop(
      NextGeneration(KindOf(Operation::kStop)), Enter(KindOf(Operation::kStop), busy),
      WhileAlive([this](std::uint64_t generation, Result<services::CaptureUpdate> result) {
        OnStopped(generation, std::move(result));
      }));
}

CaptureStatus CaptureController::Status() const {
  if (in_flight(KindOf(Operation::kStart)) > 0) {
    return canceling_ ? CaptureStatus::kStopping : CaptureStatus::kStarting;
  }
  if (ended_) {
    return CaptureStatus::kEnded;
  }
  return in_flight(KindOf(Operation::kStop)) > 0 ? CaptureStatus::kStopping : update_.status;
}

bool CaptureController::Enabled(CaptureCommand command) const {
  const Inputs inputs{.stopped = stopped(),
                      .status = update_.status,
                      .captured = captured_,
                      .clearing = update_.clearing,
                      .canceling = canceling_,
                      .starting = in_flight(KindOf(Operation::kStart)),
                      .stopping = in_flight(KindOf(Operation::kStop)),
                      .loading = in_flight(KindOf(Operation::kLoad)),
                      .exporting = in_flight(KindOf(Operation::kExport))};
  return kRules.at(static_cast<std::size_t>(command)).enabled(inputs);
}

void CaptureController::Publish() {
  CaptureState next{.capture = update_,
                    .failure = failure_,
                    .loading = in_flight(KindOf(Operation::kLoad)) > 0,
                    .exported = export_,
                    .busy_count = busy_count(),
                    .background_count = background_count(),
                    .enablement = {}};
  next.capture.status = Status();
  for (std::size_t i = 0; i < kCaptureCommandCount; ++i) {
    const auto command = static_cast<CaptureCommand>(i);
    next.enablement.Set(command, Enabled(command));
  }
  if (next == published_) {
    return;
  }
  published_ = next;
  view_.ShowCaptureState(next);  // Its own copy: a command the view gives publishes again.
}

}  // namespace qi::controllers
