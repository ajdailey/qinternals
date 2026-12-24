#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

enum class CaptureCommand : std::uint8_t { kStart, kStop, kClear, kExport, kLoad };
inline constexpr std::size_t kCaptureCommandCount = 5;

using CaptureEnablement = Enablement<CaptureCommand, kCaptureCommandCount>;

// What a failed operation reports; empty text for none.
struct CaptureFailure {
  std::uint32_t code = 0;  // Win32, as services::kErrorElevationRequired.
  std::wstring text{};

  friend bool operator==(const CaptureFailure&, const CaptureFailure&) = default;
};

enum class ExportStatus : std::uint8_t { kNone, kWriting, kWritten, kFailed, kCanceled };

// The last export asked for.
struct ExportState {
  ExportStatus status = ExportStatus::kNone;
  services::ExportProgress progress{};  // The rows written, of kWritten all of them.
  std::wstring path{};                  // As asked for; of kWritten where the file is.
  bool held = false;                    // Of kWritten: services::ExportedFile::held.
  CaptureFailure failure{};             // Of kFailed.

  friend bool operator==(const ExportState&, const ExportState&) = default;
};

struct CaptureState {
  // `status` is kStarting from StartCapture until the start's result, and kEnded, with its reason,
  // from a capture's own end until the next start. The rest is the service's last state.
  services::CaptureUpdate capture{};
  CaptureFailure failure{};  // Of the last start, stop or load; none of a canceled one.
  bool loading = false;      // A load is in flight.
  ExportState exported{};
  std::size_t busy_count = 0;
  std::size_t background_count = 0;
  CaptureEnablement enablement{};

  friend bool operator==(const CaptureState&, const CaptureState&) = default;
};

// The capture's view. Called on the controller thread only. It may call the controller's commands.
class CaptureView {
 public:
  CaptureView() = default;
  CaptureView(const CaptureView&) = delete;
  CaptureView& operator=(const CaptureView&) = delete;
  CaptureView(CaptureView&&) = delete;
  CaptureView& operator=(CaptureView&&) = delete;
  virtual ~CaptureView() = default;

  virtual void ShowCaptureState(const CaptureState& state) = 0;
};

// The activity capture's controller: start, stop, clear, export and load, and the state they leave.
// A capture that ends by itself is stopped here, which stores its last events. A running capture
// raises the background count, not the busy count. Confined to the controller thread; `service` and
// `view` outlive it.
class CaptureController final : public ControllerBase {
 public:
  CaptureController(services::CaptureService& service, CaptureView& view);
  CaptureController(const CaptureController&) = delete;
  CaptureController& operator=(const CaptureController&) = delete;
  CaptureController(CaptureController&&) = delete;
  CaptureController& operator=(CaptureController&&) = delete;
  ~CaptureController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, a start, an export and a load canceled, and no result
  // applied from here on. The program's shutdown stops a running capture. Idempotent.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void StartCapture(services::CaptureStart start);
  // During a start it cancels that start, or stops the capture when the start won.
  void StopCapture();
  void ClearCapture();
  void ExportCapture(std::wstring path);
  // Ends an export in progress without a file; nothing otherwise.
  void CancelExport();
  // Shows the capture file at `path` in place of the last capture, which stays when the load fails.
  void LoadCapture(std::wstring path);
  // Ends a load in progress; nothing otherwise.
  void CancelLoad();

  [[nodiscard]] const CaptureState& state() const noexcept { return published_; }

  // What the enablement rules (capture_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    services::CaptureStatus status = services::CaptureStatus::kStopped;  // The service's.
    bool captured = false;      // A start or a load has succeeded.
    bool clearing = false;      // A Clear has not shown yet.
    bool canceling = false;     // The start in flight was canceled.
    std::size_t starting = 0;   // Starts in flight,
    std::size_t stopping = 0;   // stops,
    std::size_t loading = 0;    // loads
    std::size_t exporting = 0;  // and exports.
  };

 private:
  void OnUpdate(std::uint64_t generation, const services::CaptureUpdate& update);
  void OnStarted(std::uint64_t generation, Result<services::CaptureUpdate> result);
  void OnStopped(std::uint64_t generation, Result<services::CaptureUpdate> result);
  void OnProgress(std::uint64_t generation, const services::ExportProgress& progress);
  void OnExported(std::uint64_t generation, Result<services::ExportedFile> result);
  void OnLoaded(std::uint64_t generation, Result<services::CaptureUpdate> result);
  // Stops a capture the last state shows as ended.
  void StopIfEnded();
  void IssueStop(services::Busy busy);
  [[nodiscard]] services::CaptureStatus Status() const;
  [[nodiscard]] bool Enabled(CaptureCommand command) const;
  void Publish();

  services::CaptureService& service_;
  CaptureView& view_;
  services::CaptureUpdate update_;
  CaptureFailure failure_;
  ExportState export_;
  bool captured_ = false;
  bool canceling_ = false;
  bool ended_ = false;  // The capture ended by itself, until the next start.
  services::Ticket start_ticket_;
  services::Ticket export_ticket_;
  services::Ticket load_ticket_;
  services::BusyGuard running_;  // While a capture runs.
  CaptureState published_;
};

}  // namespace qi::controllers
