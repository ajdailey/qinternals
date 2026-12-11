#pragma once

#include <cstddef>
#include <cstdint>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/about_service.h"
#include "qi/services/operation.h"

namespace qi::controllers {

// The About commands, in their enablement table (about_controller.cpp).
enum class AboutCommand : std::uint8_t {
  kAbout,        // Help > About.
  kCopyDetails,  // About's Copy Details.
  kOpenLink,     // About's project link.
};
inline constexpr std::size_t kAboutCommandCount = 3;

using AboutEnablement = Enablement<AboutCommand, kAboutCommandCount>;

struct AboutState {
  bool open = false;       // The About dialog is open.
  bool has_facts = false;  // The runtime facts arrived.
  std::size_t busy_count = 0;
  AboutEnablement enablement;

  friend bool operator==(const AboutState&, const AboutState&) = default;
};

// The About dialog as its controller drives it. Called on the controller thread only.
class AboutView {
 public:
  AboutView() = default;
  AboutView(const AboutView&) = delete;
  AboutView& operator=(const AboutView&) = delete;
  AboutView(AboutView&&) = delete;
  AboutView& operator=(AboutView&&) = delete;
  virtual ~AboutView() = default;

  virtual void ShowAboutState(const AboutState& state) = 0;
  // Opens the modal About dialog over the window the command came from. The view opens it after
  // the call returns, from its own message.
  virtual void OpenAbout() = 0;
  // The title line and the runtime facts, once read.
  virtual void ShowAboutFacts(const services::AboutLines& lines) = 0;
};

// Help > About: opens the dialog at once and reads the runtime facts on a worker, which fill it
// when they arrive; Copy Details once they have; the project link. A failed read or link is a
// notice. Confined to the controller thread; `service`, `view` and `notices` outlive it.
class AboutController final : public ControllerBase {
 public:
  AboutController(services::AboutService& service, AboutView& view, Notices& notices);
  AboutController(const AboutController&) = delete;
  AboutController& operator=(const AboutController&) = delete;
  AboutController(AboutController&&) = delete;
  AboutController& operator=(AboutController&&) = delete;
  ~AboutController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the operations canceled, and no result applied
  // from here on. Idempotent.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void Open();
  void OpenLink();
  // View input: the About dialog closed.
  void Closed();

  [[nodiscard]] const AboutState& state() const noexcept { return published_; }

  // What the enablement rules (about_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool open = false;
    bool has_facts = false;
    std::size_t opening_link = 0;  // Project-link operations in flight.
  };

 private:
  void OnFacts(std::uint64_t generation, Result<services::AboutLines> lines);
  void OnLink(std::uint64_t generation, Result<void> opened);
  [[nodiscard]] bool Enabled(AboutCommand command) const;
  void Publish();

  services::AboutService& service_;
  AboutView& view_;
  Notices& notices_;
  bool open_ = false;
  bool has_facts_ = false;
  services::Ticket facts_;
  services::Ticket link_;
  AboutState published_;
};

}  // namespace qi::controllers
