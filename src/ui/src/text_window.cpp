#include "qi/ui/text_window.h"

#include <windows.h>

#include <string>

#include "qi/ui/strings.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {
namespace {

constexpr int kEditId = 100;
constexpr int kCopyId = 101;

}  // namespace

void TextWindow::OnCreate() {
  edit_ = AddControl(L"EDIT", L"",
                     WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | ES_MULTILINE | ES_READONLY |
                         ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                     kEditId, WS_EX_CLIENTEDGE);
  // 0: the edit's maximum, past the 32,767-character default.
  static_cast<void>(SendMessageW(edit_, EM_SETLIMITTEXT, 0, 0));
  if (callbacks_.copy) {
    copy_ = AddControl(L"BUTTON", Text(IDS_BUTTON_COPY), WS_TABSTOP | BS_PUSHBUTTON, kCopyId);
  }
  close_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CLOSE), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  static_cast<void>(SetFocus(close_));
}

void TextWindow::Layout(const RECT& client) {
  const int margin = 2 * metrics().gap;
  const int buttons =
      copy_ != nullptr ? LayoutButtons(client, {copy_, close_}) : LayoutButtons(client, {close_});
  static_cast<void>(MoveWindow(edit_, client.left + margin, client.top + margin,
                               (client.right - client.left) - (2 * margin),
                               buttons - margin - (client.top + margin), TRUE));
}

void TextWindow::SetText(const std::wstring& text) {
  static_cast<void>(SetWindowTextW(edit_, text.c_str()));
  static_cast<void>(SendMessageW(edit_, EM_SETSEL, 0, 0));
  static_cast<void>(SendMessageW(edit_, EM_SCROLLCARET, 0, 0));
}

std::wstring TextWindow::text() const {
  const int length = GetWindowTextLengthW(edit_);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  const int read = GetWindowTextW(edit_, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(read > 0 ? read : 0));
  return text;
}

void TextWindow::SetCopyEnabled(bool enabled) {
  if (copy_ != nullptr) {
    if (!enabled && GetFocus() == copy_) {
      static_cast<void>(SetFocus(close_));  // The focus moves on, so Tab keeps working.
    }
    static_cast<void>(EnableWindow(copy_, enabled ? TRUE : FALSE));
  }
}

void TextWindow::Raise() {
  if (hwnd() != nullptr) {
    if (IsIconic(hwnd()) != FALSE) {
      static_cast<void>(ShowWindow(hwnd(), SW_RESTORE));
    }
    static_cast<void>(SetForegroundWindow(hwnd()));
  }
}

bool TextWindow::OnCommand(int id, int /*code*/) {
  if (id == kCopyId && callbacks_.copy) {
    callbacks_.copy();
    return true;
  }
  return false;
}

void TextWindow::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

}  // namespace qi::ui
