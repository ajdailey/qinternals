#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "qi/common/expected.h"
#include "qi/controllers/controller_base.h"
#include "qi/controllers/notice.h"
#include "qi/services/operation.h"
#include "qi/services/symbol_service.h"

namespace qi::controllers {

// The Options > Symbols commands, in their enablement table (symbols_controller.cpp).
enum class SymbolsCommand : std::uint8_t {
  kOpen,        // Options > Symbols.
  kTest,        // The dialog's Test.
  kStopTest,    // Its Stop.
  kClearCache,  // Its Clear Cache.
  kOpenCache,   // Its Open.
  kApply,       // Its OK.
};
inline constexpr std::size_t kSymbolsCommandCount = 6;

using SymbolsEnablement = Enablement<SymbolsCommand, kSymbolsCommandCount>;

// The dialog's last result, which it shows under its fields.
enum class SymbolsOutcomeKind : std::uint8_t {
  kNone,
  kTesting,
  kTested,           // test
  kTestFailed,       // error
  kCleared,          // cleared
  kClearFailed,      // error
  kOpenFailed,       // error
  kCacheNotCreated,  // Test or Open: services::kErrorCacheNotCreated.
  kRefused,          // problem: OK, Test, Clear Cache or Open with a choice the dialog refuses.
};

struct SymbolsOutcome {
  SymbolsOutcomeKind kind = SymbolsOutcomeKind::kNone;
  services::SymbolTestResult test{};
  services::SymbolCacheCleared cleared{};
  std::optional<services::SymbolChoiceProblem> problem{};
  std::wstring error{};

  friend bool operator==(const SymbolsOutcome&, const SymbolsOutcome&) = default;
};

struct SymbolsState {
  bool open = false;     // The dialog is open.
  bool testing = false;  // A Test runs.
  std::size_t busy_count = 0;
  SymbolsOutcome outcome;
  SymbolsEnablement enablement;

  friend bool operator==(const SymbolsState&, const SymbolsState&) = default;
};

// The Options > Symbols dialog as its controller drives it. Called on the controller thread only.
class SymbolsView {
 public:
  SymbolsView() = default;
  SymbolsView(const SymbolsView&) = delete;
  SymbolsView& operator=(const SymbolsView&) = delete;
  SymbolsView(SymbolsView&&) = delete;
  SymbolsView& operator=(SymbolsView&&) = delete;
  virtual ~SymbolsView() = default;

  virtual void ShowSymbolsState(const SymbolsState& state) = 0;
  // Opens the modal dialog over the window the command came from, filled with `choice`;
  // `default_cache` is the folder used when none is chosen. The view opens it after the call
  // returns, from its own message.
  virtual void OpenSymbols(const services::SymbolChoice& choice,
                           const std::wstring& default_cache) = 0;
};

// Options > Symbols: the server and cache folder in force, Test, Clear Cache and Open for the
// choice in the dialog, and OK, which puts a choice in force. The fields' text is taken trimmed of
// spaces, an empty cache field as the default folder. Each choice is checked first (Clear Cache and
// Open check the cache folder only); a refused one is an outcome the dialog shows, and nothing
// runs. A field change clears the outcome shown, but for "Testing". The first server set gives a
// notice that symbol requests go to it. Closing the dialog cancels a Test. Confined to the
// controller thread; `service`, `view` and `notices` outlive it.
class SymbolsController final : public ControllerBase {
 public:
  SymbolsController(services::SymbolService& service, SymbolsView& view, Notices& notices);
  SymbolsController(const SymbolsController&) = delete;
  SymbolsController& operator=(const SymbolsController&) = delete;
  SymbolsController(SymbolsController&&) = delete;
  SymbolsController& operator=(SymbolsController&&) = delete;
  ~SymbolsController();

  // Shows the initial state.
  void Start();
  // Shutdown step 1: every command disabled, the operations canceled, and no result applied
  // from here on. Idempotent.
  void Stop();

  // Commands; each does nothing while its enablement is off.
  void Open();
  // Each takes the dialog's fields as typed.
  void Test(const services::SymbolChoice& fields);
  void StopTest();
  void ClearCache(const services::SymbolChoice& fields);
  void OpenCache(const services::SymbolChoice& fields);
  // Puts the choice in force; the problem when it is refused, so the dialog stays open.
  [[nodiscard]] std::optional<services::SymbolChoiceProblem> Apply(
      const services::SymbolChoice& fields);
  // View input: a field changed; the dialog closed.
  void FieldsChanged();
  void Closed();

  [[nodiscard]] const SymbolsState& state() const noexcept { return published_; }

  // What the enablement rules (symbols_controller.cpp) read.
  struct EnablementInputs {
    bool stopped = false;
    bool open = false;
    std::size_t testing = 0;   // Tests in flight, a closed dialog's draining one included.
    bool test_live = false;    // A Test of this dialog runs.
    std::size_t clearing = 0;  // Clear Cache operations in flight.
    std::size_t opening = 0;   // Open operations in flight.
  };

 private:
  // `fields` trimmed, with the default cache for an empty field.
  [[nodiscard]] services::SymbolChoice Normalized(const services::SymbolChoice& fields) const;
  // False, with the refusal as the outcome, for a choice the dialog refuses.
  [[nodiscard]] bool Accepts(const services::SymbolChoice& choice);
  void OnTested(std::uint64_t generation, Result<services::SymbolTestResult> result);
  void OnCleared(std::uint64_t generation, Result<services::SymbolCacheCleared> result);
  void OnOpened(std::uint64_t generation, Result<void> result);
  [[nodiscard]] bool Enabled(SymbolsCommand command) const;
  void Publish();

  services::SymbolService& service_;
  SymbolsView& view_;
  Notices& notices_;
  bool open_ = false;
  bool test_live_ = false;
  SymbolsOutcome outcome_;
  services::Ticket test_;
  services::Ticket clear_;
  services::Ticket open_cache_;
  SymbolsState published_;
};

}  // namespace qi::controllers
