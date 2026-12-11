#pragma once

#include <windows.h>

#include <functional>
#include <string>

#include "qi/ui/dialog.h"

namespace qi::ui {

// A window of read-only text with an optional Copy button and Close: Show Log (modeless) and
// About's Licenses (modal). The edit holds text past the 32,767-character default limit. Opens
// at the first line with Close focused.
class TextWindow final : public Dialog {
 public:
  struct Callbacks {
    std::function<void()> copy;    // Copy pressed; empty: no Copy button.
    std::function<void()> closed;  // The window closed (OnClosed rules apply).
  };

  TextWindow(const DialogContext& context, Callbacks callbacks)
      : Dialog(context), callbacks_(std::move(callbacks)) {}

  // Replaces the text, scrolled to the first line.
  void SetText(const std::wstring& text);
  [[nodiscard]] std::wstring text() const;
  void SetCopyEnabled(bool enabled);
  // Shows and activates the window.
  void Raise();

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  void OnClosed() override;

  Callbacks callbacks_;
  HWND edit_ = nullptr;
  HWND copy_ = nullptr;
  HWND close_ = nullptr;
};

}  // namespace qi::ui
