#include "qi/ui/symbols_dialog.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "folder_picker.h"
#include "page_controls.h"
#include "qi/controllers/symbols_controller.h"
#include "qi/services/symbol_service.h"
#include "qi/ui/accessible_names.h"
#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

using controllers::SymbolsCommand;
using controllers::SymbolsOutcomeKind;

constexpr SIZE kSymbolsSize{.cx = 600, .cy = 250};  // Logical pixels.
// Posted by Browse: the folder chooser runs a message loop, so it starts from a message of its
// own, outside the WM_COMMAND's timed task.
constexpr UINT kBrowseMessage = WM_APP + 1;
// Widths and heights in text lines of the dialog font.
constexpr int kLabelWidth = 7;
constexpr int kWideButton = 8;
constexpr int kButton = 5;
constexpr int kNoteLines = 2;
constexpr int kResultLines = 3;

void Place(HWND control, int left, int top, int width, int height) {
  static_cast<void>(MoveWindow(control, left, top, std::max(width, 0), std::max(height, 0), TRUE));
}

// Enables or disables `control`; a disabled control that had the focus hands it to `next`, so Tab
// keeps working.
void Enable(HWND control, bool enabled, HWND next) {
  if (!enabled && GetFocus() == control) {
    static_cast<void>(SetFocus(next));
  }
  static_cast<void>(EnableWindow(control, enabled ? TRUE : FALSE));
}

[[nodiscard]] int ProblemText(services::SymbolChoiceProblem problem) noexcept {
  switch (problem) {
    case services::SymbolChoiceProblem::kNotHttps:
      return IDS_SYMBOLS_NOT_HTTPS;
    case services::SymbolChoiceProblem::kNoHost:
      return IDS_SYMBOLS_NO_HOST;
    case services::SymbolChoiceProblem::kCredentials:
      return IDS_SYMBOLS_CREDENTIALS;
    case services::SymbolChoiceProblem::kQuery:
      return IDS_SYMBOLS_QUERY;
    case services::SymbolChoiceProblem::kFragment:
      return IDS_SYMBOLS_FRAGMENT;
    case services::SymbolChoiceProblem::kUrlCharacter:
      return IDS_SYMBOLS_URL_CHARACTER;
    case services::SymbolChoiceProblem::kCacheNotLocal:
      return IDS_SYMBOLS_CACHE_NOT_LOCAL;
    case services::SymbolChoiceProblem::kCacheCharacter:
      return IDS_SYMBOLS_CACHE_CHARACTER;
  }
  return IDS_SYMBOLS_NOT_HTTPS;
}

[[nodiscard]] std::wstring OutcomeText(const controllers::SymbolsOutcome& outcome) {
  switch (outcome.kind) {
    case SymbolsOutcomeKind::kNone:
      return {};
    case SymbolsOutcomeKind::kTesting:
      return Text(IDS_SYMBOLS_TESTING);
    case SymbolsOutcomeKind::kTested:
      return Format(outcome.test.downloaded ? IDS_SYMBOLS_DOWNLOADED : IDS_SYMBOLS_IN_CACHE,
                    outcome.test.symbol, outcome.test.pdb, outcome.test.size,
                    outcome.test.took.count());
    case SymbolsOutcomeKind::kTestFailed:
      return Format(IDS_SYMBOLS_TEST_FAILED, outcome.error);
    case SymbolsOutcomeKind::kCleared:
      return outcome.cleared.kept > 0
                 ? Format(IDS_SYMBOLS_CLEARED_KEPT, outcome.cleared.removed, outcome.cleared.kept)
                 : Format(IDS_SYMBOLS_CLEARED, outcome.cleared.removed);
    case SymbolsOutcomeKind::kClearFailed:
      return Format(IDS_SYMBOLS_CLEAR_FAILED, outcome.error);
    case SymbolsOutcomeKind::kOpenFailed:
      return Format(IDS_SYMBOLS_OPEN_FAILED, outcome.error);
    case SymbolsOutcomeKind::kCacheNotCreated:
      return Text(IDS_SYMBOLS_CACHE_NOT_CREATED);
    case SymbolsOutcomeKind::kRefused:
      return outcome.problem ? Text(ProblemText(*outcome.problem)) : std::wstring();
  }
  return {};
}

}  // namespace

SymbolsDialog::SymbolsDialog(const DialogContext& context, services::SymbolChoice choice,
                             std::wstring default_cache, Callbacks callbacks)
    : Dialog(context),
      choice_(std::move(choice)),
      default_cache_(std::move(default_cache)),
      callbacks_(std::move(callbacks)) {}

SymbolsDialog::~SymbolsDialog() = default;

services::SymbolChoice SymbolsDialog::Choice() const {
  return {.server = detail::WindowText(server_), .cache = detail::WindowText(cache_)};
}

void SymbolsDialog::OnCreate() {
  server_label_ = AddControl(L"STATIC", Text(IDS_SYMBOLS_SERVER), SS_LEFT | SS_CENTERIMAGE, -1);
  server_ =
      AddControl(L"EDIT", choice_.server, WS_TABSTOP | ES_AUTOHSCROLL, kServerId, WS_EX_CLIENTEDGE);
  microsoft_ = AddControl(L"BUTTON", Text(IDS_BUTTON_MICROSOFT_SERVER), WS_TABSTOP | BS_PUSHBUTTON,
                          kMicrosoftId);
  cache_label_ = AddControl(L"STATIC", Text(IDS_SYMBOLS_CACHE), SS_LEFT | SS_CENTERIMAGE, -1);
  cache_ =
      AddControl(L"EDIT", choice_.cache, WS_TABSTOP | ES_AUTOHSCROLL, kCacheId, WS_EX_CLIENTEDGE);
  browse_ = AddControl(L"BUTTON", Text(IDS_BUTTON_BROWSE), WS_TABSTOP | BS_PUSHBUTTON, kBrowseId);
  open_ = AddControl(L"BUTTON", Text(IDS_BUTTON_OPEN_FOLDER), WS_TABSTOP | BS_PUSHBUTTON, kOpenId);
  note_ = AddControl(L"STATIC", Text(IDS_SYMBOLS_NOTE), SS_LEFT | SS_NOPREFIX, -1);
  result_ = AddControl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, -1);
  test_ = AddControl(L"BUTTON", Text(IDS_BUTTON_TEST), WS_TABSTOP | BS_PUSHBUTTON, kTestId);
  stop_ = AddControl(L"BUTTON", Text(IDS_BUTTON_STOP), WS_TABSTOP | BS_PUSHBUTTON, kStopId);
  clear_ =
      AddControl(L"BUTTON", Text(IDS_BUTTON_CLEAR_CACHE), WS_TABSTOP | BS_PUSHBUTTON, kClearId);
  ok_ = AddControl(L"BUTTON", Text(IDS_BUTTON_OK), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  cancel_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CANCEL), WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL);
  names_ = std::make_unique<AccessibleNames>();
  names_->Name(server_, Text(IDS_SYMBOLS_SERVER_NAME));
  names_->Name(cache_, Text(IDS_SYMBOLS_CACHE_NAME));
  names_->Name(result_, Text(IDS_SYMBOLS_RESULT_NAME));
  names_->Live(result_);
  static_cast<void>(SetFocus(server_));
}

void SymbolsDialog::Layout(const RECT& client) {
  const Metrics& m = metrics();
  const int margin = 2 * m.gap;
  const int label = kLabelWidth * m.text;
  const int wide = kWideButton * m.text;
  const int button = kButton * m.text;
  const int right = client.right - margin;
  int top = margin;
  Place(server_label_, margin, top, label, m.row);
  Place(microsoft_, right - wide, top, wide, m.row);
  Place(server_, margin + label, top, right - wide - m.gap - margin - label, m.row);
  top += m.row + m.gap;
  Place(cache_label_, margin, top, label, m.row);
  Place(open_, right - button, top, button, m.row);
  Place(browse_, right - (2 * button) - m.gap, top, button, m.row);
  Place(cache_, margin + label, top, right - (2 * button) - (2 * m.gap) - margin - label, m.row);
  top += m.row + (2 * m.gap);
  Place(note_, margin, top, right - margin, kNoteLines * m.text);
  top += (kNoteLines * m.text) + m.gap;
  Place(result_, margin, top, right - margin, kResultLines * m.text);
  static_cast<void>(LayoutButtons(client, {test_, stop_, clear_, ok_, cancel_}));
}

bool SymbolsDialog::OnCommand(int id, int code) {
  // A field's change clears a result that no longer matches it; nothing else but a click acts.
  if (code != BN_CLICKED || id == kServerId || id == kCacheId) {
    if (code == EN_CHANGE && (id == kServerId || id == kCacheId) && callbacks_.fields_changed) {
      callbacks_.fields_changed();
    }
    return id == kServerId || id == kCacheId;
  }
  switch (id) {
    case kMicrosoftId:
      static_cast<void>(
          SetWindowTextW(server_, std::wstring(services::kMicrosoftSymbolServer).c_str()));
      return true;
    case kBrowseId:
      static_cast<void>(PostMessageW(hwnd(), kBrowseMessage, 0, 0));
      return true;
    case kOpenId:
      if (callbacks_.open_cache) {
        callbacks_.open_cache(Choice());
      }
      return true;
    case kTestId:
      if (callbacks_.test) {
        callbacks_.test(Choice());
      }
      return true;
    case kStopId:
      if (callbacks_.stop) {
        callbacks_.stop();
      }
      return true;
    case kClearId:
      if (callbacks_.clear) {
        callbacks_.clear(Choice());
      }
      return true;
    case IDOK:
      // A refused choice keeps the dialog open; the state shows why.
      return callbacks_.apply && callbacks_.apply(Choice()).has_value();
    default:
      return false;
  }
}

LRESULT SymbolsDialog::Handle(UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == kBrowseMessage) {
    Browse();
    return 0;
  }
  return Dialog::Handle(message, wparam, lparam);
}

void SymbolsDialog::Browse() {
  // Owned by this dialog, the innermost modal; its own message loop runs until it closes. It
  // opens at the cache field's folder.
  if (const std::optional<std::wstring> folder =
          detail::PickFolder(hwnd(), Text(IDS_SYMBOLS_BROWSE_TITLE), detail::WindowText(cache_))) {
    static_cast<void>(SetWindowTextW(cache_, folder->c_str()));
  }
}

void SymbolsDialog::Show(const controllers::SymbolsState& state) {
  const auto on = [&state](SymbolsCommand command) { return state.enablement.enabled(command); };
  Enable(test_, on(SymbolsCommand::kTest), stop_);
  Enable(stop_, on(SymbolsCommand::kStopTest), test_);
  Enable(clear_, on(SymbolsCommand::kClearCache), server_);
  Enable(open_, on(SymbolsCommand::kOpenCache), cache_);
  Enable(ok_, on(SymbolsCommand::kApply), cancel_);
  ShowOutcome(state.outcome);
}

void SymbolsDialog::ShowOutcome(const controllers::SymbolsOutcome& outcome) {
  const std::wstring text = OutcomeText(outcome);
  if (detail::WindowText(result_) == text) {
    return;
  }
  static_cast<void>(SetWindowTextW(result_, text.c_str()));
  NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, result_, OBJID_CLIENT, CHILDID_SELF);
}

void SymbolsDialog::OnClosing() {
  names_.reset();  // While the controls it annotated exist.
}

void SymbolsDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

SymbolsWindow::SymbolsWindow(const DialogContext& context, std::function<HWND()> owner,
                             std::function<void(const controllers::SymbolsState&)> on_state)
    : context_(context), owner_(std::move(owner)), on_state_(std::move(on_state)) {}

SymbolsWindow::~SymbolsWindow() = default;

SymbolsDialog* SymbolsWindow::dialog() const noexcept {
  return dialog_ && dialog_->hwnd() != nullptr ? dialog_.get() : nullptr;
}

void SymbolsWindow::ShowSymbolsState(const controllers::SymbolsState& state) {
  state_ = state;
  if (SymbolsDialog* open = dialog()) {
    open->Show(state);
  }
  if (on_state_) {
    on_state_(state);
  }
}

void SymbolsWindow::Defer(workers::TaskName name, std::function<void()> task) {
  context_.dispatcher->Defer(name, [alive = std::weak_ptr<int>(alive_), run = std::move(task)] {
    if (!alive.expired()) {
      run();
    }
  });
}

void SymbolsWindow::OpenSymbols(const services::SymbolChoice& choice,
                                const std::wstring& default_cache) {
  struct Opening {
    services::SymbolChoice choice;
    std::wstring default_cache;
  };
  Defer(L"open Symbols", [this, opening = std::make_shared<const Opening>(
                                    Opening{.choice = choice, .default_cache = default_cache})] {
    if (controller_ == nullptr) {
      return;  // Close stopped the controller.
    }
    const auto release = [this, alive = std::weak_ptr<int>(alive_)] {
      if (alive.expired()) {
        return;
      }
      if (controller_ != nullptr) {
        controller_->Closed();
      }
      Defer(L"release Symbols", [this] {
        if (dialog() == nullptr) {
          dialog_.reset();
        }
      });
    };
    dialog_ = std::make_unique<SymbolsDialog>(
        context_, opening->choice, opening->default_cache,
        SymbolsDialog::Callbacks{.test =
                                     [this](const services::SymbolChoice& chosen) {
                                       if (controller_ != nullptr) {
                                         controller_->Test(chosen);
                                       }
                                     },
                                 .stop =
                                     [this] {
                                       if (controller_ != nullptr) {
                                         controller_->StopTest();
                                       }
                                     },
                                 .clear =
                                     [this](const services::SymbolChoice& chosen) {
                                       if (controller_ != nullptr) {
                                         controller_->ClearCache(chosen);
                                       }
                                     },
                                 .open_cache =
                                     [this](const services::SymbolChoice& chosen) {
                                       if (controller_ != nullptr) {
                                         controller_->OpenCache(chosen);
                                       }
                                     },
                                 .apply = [this](const services::SymbolChoice& chosen)
                                     -> std::optional<services::SymbolChoiceProblem> {
                                   return controller_ != nullptr ? controller_->Apply(chosen)
                                                                 : std::nullopt;
                                 },
                                 .fields_changed =
                                     [this] {
                                       if (controller_ != nullptr) {
                                         controller_->FieldsChanged();
                                       }
                                     },
                                 .closed = release});
    // Owned by the innermost modal over the window the command came from.
    const HWND owner = context_.modals->Owner(owner_());
    if (!dialog_->Open(owner, Text(IDS_SYMBOLS_TITLE), kSymbolsSize, true, false)) {
      dialog_.reset();
      if (controller_ != nullptr) {
        controller_->Closed();
      }
      return;
    }
    dialog_->Show(state_);
  });
}

void SymbolsWindow::ApplyTheme() {
  if (SymbolsDialog* open = dialog()) {
    open->ApplyTheme();
  }
}

void SymbolsWindow::Close() {
  controller_ = nullptr;
  dialog_.reset();
}

}  // namespace qi::ui
