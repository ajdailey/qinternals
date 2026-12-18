#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "qi/controllers/symbols_controller.h"
#include "qi/services/symbol_service.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/dialog.h"
#include "qi/workers/dispatcher.h"

namespace qi::ui {

// Options > Symbols, modal: the server's URL with a button that fills in Microsoft's server, the
// cache folder with Browse and Open, Test, Stop and Clear Cache, and the last result under them.
// Every command hands the controller the fields as typed; OK puts the choice in force, or shows why
// it is refused and stays open. A field change is controller input. The dialog stays usable while
// a command runs. Browse runs the folder chooser from a message of its own, untimed, as its message
// loop is the user's time. Show renders the controller's state.
class SymbolsDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<void(const services::SymbolChoice&)> test;
    std::function<void()> stop;
    std::function<void(const services::SymbolChoice&)> clear;
    std::function<void(const services::SymbolChoice&)> open_cache;
    std::function<std::optional<services::SymbolChoiceProblem>(const services::SymbolChoice&)>
        apply;
    std::function<void()> fields_changed;
    std::function<void()> closed;  // OnClosed rules apply.
  };
  SymbolsDialog(const DialogContext& context, services::SymbolChoice choice,
                std::wstring default_cache, Callbacks callbacks);
  SymbolsDialog(const SymbolsDialog&) = delete;
  SymbolsDialog& operator=(const SymbolsDialog&) = delete;
  SymbolsDialog(SymbolsDialog&&) = delete;
  SymbolsDialog& operator=(SymbolsDialog&&) = delete;
  ~SymbolsDialog() override;

  void Show(const controllers::SymbolsState& state);

  // For the GUI tests.
  [[nodiscard]] HWND server() const noexcept { return server_; }
  [[nodiscard]] HWND cache() const noexcept { return cache_; }
  [[nodiscard]] HWND result() const noexcept { return result_; }
  [[nodiscard]] HWND test() const noexcept { return test_; }
  [[nodiscard]] HWND stop() const noexcept { return stop_; }
  [[nodiscard]] HWND clear() const noexcept { return clear_; }
  // The fields as typed.
  [[nodiscard]] services::SymbolChoice Choice() const;

  static constexpr int kServerId = 420;
  static constexpr int kMicrosoftId = 421;
  static constexpr int kCacheId = 422;
  static constexpr int kBrowseId = 423;
  static constexpr int kOpenId = 424;
  static constexpr int kTestId = 425;
  static constexpr int kStopId = 426;
  static constexpr int kClearId = 427;

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  void OnClosing() override;
  void OnClosed() override;
  // The folder chooser's own message loop; the chosen folder goes into the cache field.
  void Browse();
  void ShowOutcome(const controllers::SymbolsOutcome& outcome);

  services::SymbolChoice choice_;
  std::wstring default_cache_;
  Callbacks callbacks_;
  std::unique_ptr<AccessibleNames> names_;
  HWND server_label_ = nullptr;
  HWND server_ = nullptr;
  HWND microsoft_ = nullptr;
  HWND cache_label_ = nullptr;
  HWND cache_ = nullptr;
  HWND browse_ = nullptr;
  HWND open_ = nullptr;
  HWND note_ = nullptr;
  HWND result_ = nullptr;
  HWND test_ = nullptr;
  HWND stop_ = nullptr;
  HWND clear_ = nullptr;
  HWND ok_ = nullptr;
  HWND cancel_ = nullptr;
};

// The view of SymbolsController: opens the dialog as a modal over the main window's innermost
// modal, renders the state into it, and reports each state to the main window (menu, busy count).
// UI thread only.
class SymbolsWindow final : public controllers::SymbolsView {
 public:
  // `owner` gives the window the command came from; `on_state` gets each state.
  SymbolsWindow(const DialogContext& context, std::function<HWND()> owner,
                std::function<void(const controllers::SymbolsState&)> on_state);
  SymbolsWindow(const SymbolsWindow&) = delete;
  SymbolsWindow& operator=(const SymbolsWindow&) = delete;
  SymbolsWindow(SymbolsWindow&&) = delete;
  SymbolsWindow& operator=(SymbolsWindow&&) = delete;
  ~SymbolsWindow() override;

  void Attach(controllers::SymbolsController& controller) noexcept { controller_ = &controller; }
  // controllers::SymbolsView.
  void ShowSymbolsState(const controllers::SymbolsState& state) override;
  void OpenSymbols(const services::SymbolChoice& choice,
                   const std::wstring& default_cache) override;

  [[nodiscard]] SymbolsDialog* dialog() const noexcept;
  [[nodiscard]] std::size_t busy_count() const noexcept { return state_.busy_count; }
  void ApplyTheme();
  // The window is ending: the controller is stopped, and the dialog goes.
  void Close();

 private:
  // Runs `task` from the next loop turn while this object exists, timed under `name`.
  void Defer(workers::TaskName name, std::function<void()> task);

  DialogContext context_;
  std::function<HWND()> owner_;
  std::function<void(const controllers::SymbolsState&)> on_state_;
  controllers::SymbolsController* controller_ = nullptr;
  controllers::SymbolsState state_;
  std::unique_ptr<SymbolsDialog> dialog_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the object.
};

}  // namespace qi::ui
