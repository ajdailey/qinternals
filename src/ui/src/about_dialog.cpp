#include "qi/ui/about_dialog.h"

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <wil/resource.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/visible_text.h"
#include "qi/native/text.h"
#include "qi/services/about_service.h"
#include "qi/ui/icons.h"
#include "qi/ui/strings.h"
#include "qi/ui/text_window.h"
#include "qi/ui/ui_resource_ids.h"
#include "qi/ui/window.h"

namespace qi::ui {
namespace {

constexpr int kLinkId = 200;
constexpr int kLicensesId = 201;
constexpr int kCopyId = 202;
constexpr int kIconSide = 48;  // Logical pixels.
constexpr SIZE kLicensesSize{.cx = 640, .cy = 480};

// An RCDATA resource of the executable as text; empty when it is missing or not UTF-8.
[[nodiscard]] std::wstring ResourceText(int id) {
  const HMODULE module = GetModuleHandleW(nullptr);
  const HRSRC found = FindResourceW(module, ResourceName(id), ResourceName(10));  // RT_RCDATA
  if (found == nullptr) {
    return {};
  }
  const HGLOBAL loaded = LoadResource(module, found);
  const void* data = loaded != nullptr ? LockResource(loaded) : nullptr;
  if (data == nullptr) {
    return {};
  }
  const std::span<const std::byte> bytes(static_cast<const std::byte*>(data),
                                         SizeofResource(module, found));
  auto text = native::Utf8ToUtf16(bytes);
  if (!text) {
    return {};
  }
  // The edit control breaks lines at CR LF only.
  std::wstring crlf;
  crlf.reserve(text->size());
  wchar_t previous = L'\0';
  for (const wchar_t c : *text) {
    if (c == L'\n' && previous != L'\r') {
      crlf.push_back(L'\r');
    }
    crlf.push_back(c);
    previous = c;
  }
  return crlf;
}

[[nodiscard]] std::wstring WindowText(HWND window) {
  const int length = GetWindowTextLengthW(window);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  const int read = GetWindowTextW(window, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(std::max(read, 0)));
  return text;
}

}  // namespace

void AboutDialog::OnCreate() {
  icon_control_ = AddControl(L"STATIC", L"", SS_ICON | SS_REALSIZEIMAGE, -1);
  title_ = AddControl(L"STATIC", Text(IDS_WINDOW_TITLE), SS_LEFT | SS_NOPREFIX, -1);
  tagline_ = AddControl(L"STATIC", Text(IDS_ABOUT_TAGLINE), SS_LEFT | SS_NOPREFIX, -1);
  link_ =
      AddControl(WC_LINK, std::format(L"<a>{}</a>", services::kProjectUrl), WS_TABSTOP, kLinkId);
  copyright_ = AddControl(L"STATIC", Text(IDS_ABOUT_COPYRIGHT), SS_LEFT | SS_NOPREFIX, -1);
  license_ = AddControl(L"STATIC", Text(IDS_ABOUT_LICENSE), SS_LEFT | SS_NOPREFIX, -1);
  facts_ = AddControl(L"EDIT", Text(IDS_ABOUT_READING),
                      WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY, -1, WS_EX_CLIENTEDGE);
  licenses_button_ =
      AddControl(L"BUTTON", Text(IDS_BUTTON_LICENSES), WS_TABSTOP | BS_PUSHBUTTON, kLicensesId);
  copy_ = AddControl(L"BUTTON", Text(IDS_BUTTON_COPY_DETAILS), WS_TABSTOP | BS_PUSHBUTTON, kCopyId);
  close_ = AddControl(L"BUTTON", Text(IDS_BUTTON_CLOSE), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
  SetCopyEnabled(false);
  SetIcon();
  static_cast<void>(SetFocus(close_));
}

void AboutDialog::SetIcon() {
  const int side = Scale(hwnd(), kIconSide);
  // About shows the variant of the theme: the Light one under Light.
  icon_ = AppIcon(side, !context().theme->dark());
  static_cast<void>(
      SendMessageW(icon_control_, STM_SETICON, std::bit_cast<WPARAM>(icon_.get()), 0));
}

void AboutDialog::Layout(const RECT& client) {
  const Metrics& m = metrics();
  const int margin = 2 * m.gap;
  const int side = Scale(hwnd(), kIconSide);
  static_cast<void>(MoveWindow(icon_control_, margin, margin, side, side, TRUE));
  const int left = margin + side + margin;
  const int width = client.right - left - margin;
  int top = margin;
  static_cast<void>(SendMessageW(title_, WM_SETFONT, std::bit_cast<WPARAM>(m.bold.get()), TRUE));
  for (HWND line : {title_, tagline_, link_, copyright_, license_}) {
    const int rows = line == tagline_ ? 2 : 1;
    static_cast<void>(MoveWindow(line, left, top, width, rows * m.text, TRUE));
    top += (rows * m.text) + (line == title_ ? m.gap : 0);
  }
  const int buttons = LayoutButtons(client, {licenses_button_, copy_, close_});
  // Licenses and Copy Details sit at the left margin, Close at the right.
  RECT licenses{};
  RECT copy{};
  static_cast<void>(GetWindowRect(licenses_button_, &licenses));
  static_cast<void>(GetWindowRect(copy_, &copy));
  const int licenses_width = licenses.right - licenses.left;
  static_cast<void>(MoveWindow(licenses_button_, margin, buttons, licenses_width, m.row, TRUE));
  static_cast<void>(MoveWindow(copy_, margin + licenses_width + m.gap, buttons,
                               copy.right - copy.left, m.row, TRUE));
  top += m.gap;
  static_cast<void>(MoveWindow(facts_, left, top, width, buttons - margin - top, TRUE));
}

void AboutDialog::ShowFacts(const std::vector<std::wstring>& lines) {
  if (lines.empty()) {
    return;
  }
  static_cast<void>(SetWindowTextW(title_, lines.front().c_str()));
  std::wstring facts;
  for (const std::wstring& line : std::span(lines).subspan(1)) {
    facts.append(VisibleText(line)).append(L"\r\n");
  }
  facts.append(Text(IDS_ABOUT_TOOLKIT)).append(L"\r\n");
  facts.append(Format(IDS_ABOUT_COMMON_CONTROLS, common_controls_));
  static_cast<void>(SetWindowTextW(facts_, facts.c_str()));
}

void AboutDialog::SetCopyEnabled(bool enabled) {
  if (!enabled && GetFocus() == copy_) {
    static_cast<void>(SetFocus(close_));
  }
  static_cast<void>(EnableWindow(copy_, enabled ? TRUE : FALSE));
}

std::wstring AboutDialog::details() const {
  return WindowText(title_) + L"\r\n" + WindowText(facts_);
}

bool AboutDialog::OnCommand(int id, int /*code*/) {
  if (id == kCopyId) {
    static_cast<void>(CopyText(hwnd(), details()));
    return true;
  }
  if (id == kLicensesId) {
    OpenLicenses();
    return true;
  }
  return false;
}

LRESULT AboutDialog::OnNotify(LPARAM lparam) {
  const NMHDR& header = *std::bit_cast<const NMHDR*>(lparam);
  if (header.idFrom == kLinkId && (header.code == NM_CLICK || header.code == NM_RETURN) &&
      callbacks_.open_link) {
    callbacks_.open_link();
  }
  return 0;
}

void AboutDialog::OnThemeChanged() {
  SetIcon();
  if (licenses_) {
    licenses_->ApplyTheme();
  }
}

void AboutDialog::OnClosing() {
  if (licenses_) {
    // A modal over About closes first, while About's window exists.
    licenses_->Close();
  }
}

void AboutDialog::OnClosed() {
  if (callbacks_.closed) {
    callbacks_.closed();
  }
}

void AboutDialog::OpenLicenses() {
  if (licenses_ && licenses_->hwnd() != nullptr) {
    licenses_->Raise();
    return;
  }
  licenses_ = std::make_unique<TextWindow>(
      context(),
      TextWindow::Callbacks{.copy = {}, .closed = [this, alive = std::weak_ptr<int>(alive_)] {
                              context().dispatcher->Defer(L"release Licenses", [this, alive] {
                                if (!alive.expired()) {
                                  licenses_.reset();
                                }
                              });
                            }});
  const HWND owner = context().modals->Owner(hwnd());
  if (!licenses_->Open(owner, Text(IDS_LICENSES_TITLE), kLicensesSize, true, true)) {
    licenses_.reset();
    return;
  }
  licenses_->SetText(ResourceText(IDR_LICENSE_TEXT) + L"\r\n\r\n" + ResourceText(IDR_NOTICE_TEXT));
}

}  // namespace qi::ui
