#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/services/verdict_text.h"

namespace qi::controllers {

// The commands on signatures, in their enablement table (signatures_controller.cpp).
enum class SignatureCommand : std::uint8_t {
  kVerifySignatures,  // Options > Verify Signatures.
  kCheckOnline,       // Options > Check Revocation Online.
  kVerifySignature,   // Verify Signature of a process or a module row.
  kCancel,            // Stop of that check in the task list.
};
inline constexpr std::size_t kSignatureCommandCount = 4;

using SignatureEnablement = Enablement<SignatureCommand, kSignatureCommandCount>;

struct SignaturesState {
  services::SignatureOptions options;
  bool checking = false;           // A Verify Signature in flight.
  std::uint64_t check_number = 0;  // Of the last one started, for Stop in the task list.
  std::size_t busy_count = 0;
  SignatureEnablement enablement;

  friend bool operator==(const SignaturesState&, const SignaturesState&) = default;
};

// The signature options and the running check as their controller drives them. Called on the
// controller thread only.
class SignaturesView {
 public:
  SignaturesView() = default;
  SignaturesView(const SignaturesView&) = delete;
  SignaturesView& operator=(const SignaturesView&) = delete;
  SignaturesView(SignaturesView&&) = delete;
  SignaturesView& operator=(SignaturesView&&) = delete;
  virtual ~SignaturesView() = default;

  // Called when any field of the state changes.
  virtual void ShowSignaturesState(const SignaturesState& state) = 0;
};

// The two signature options, saved as they change, and Verify Signature: one check at a time, busy,
// under the options of the moment, its result a notice that names the file, the signer and the
// verdict. Turning Check Revocation Online off during an online check starts it again without the
// servers; the old one is dropped, though a check already inside Windows runs to its end. The
// lists' controllers follow the options and run their own lazy checks (FileFactsTracker). Turning
// Verify Signatures on while the servers are asked gives a notice that says so and names the option
// that stops it. Confined to the controller thread; the services, `notices` and `view` outlive it.
class SignaturesController final : public ControllerBase {
 public:
  SignaturesController(services::FileFactsService& files, services::SettingsService& settings,
                       Notices& notices, SignaturesView& view, services::VerdictWords words);
  SignaturesController(const SignaturesController&) = delete;
  SignaturesController& operator=(const SignaturesController&) = delete;
  SignaturesController(SignaturesController&&) = delete;
  SignaturesController& operator=(SignaturesController&&) = delete;
  ~SignaturesController();

  // Shows the initial state; `follow` gets the options now and after each change.
  void Start(std::function<void(const services::SignatureOptions&)> follow);
  // Shutdown step 1: every command disabled, the check canceled, and no result applied from here
  // on. Idempotent.
  void Stop();

  void ToggleVerify();
  void ToggleOnline();
  // The facts a check found, null when it was canceled or could not be made.
  using Checked = std::function<void(const services::FileFactsPointer& facts)>;
  // Checks `file`, which the notice calls `name`; `done` runs before the notice. False, and nothing
  // runs, while the command is disabled or for no file.
  bool Verify(const services::CheckedFile& file, std::wstring name, Checked done);
  void Cancel();

  [[nodiscard]] const SignaturesState& state() const noexcept { return published_; }
  // The service the checks run through, for a list's own FileFactsTracker.
  [[nodiscard]] services::FileFactsService& files() const noexcept { return files_; }

 private:
  // What a Verify Signature checks, kept to start it again.
  struct Running {
    services::CheckedFile file;
    std::wstring name;
    Checked done;
    bool online = false;
    bool canceled = false;  // By the user: not started again.
  };
  void Choose(const services::SignatureOptions& next);
  void StartCheck(Running running);
  void OnChecked(std::uint64_t generation, const Result<services::FileFactsPointer>& result);
  [[nodiscard]] bool Enabled(SignatureCommand command) const;
  void Publish();

  services::FileFactsService& files_;
  services::SettingsService& settings_;
  Notices& notices_;
  SignaturesView& view_;
  services::VerdictWords words_;
  services::SignatureOptions options_;
  std::function<void(const services::SignatureOptions&)> follow_;
  services::Ticket check_;
  std::optional<Running> running_;
  std::uint64_t check_number_ = 0;
  SignaturesState published_;
};

}  // namespace qi::controllers
