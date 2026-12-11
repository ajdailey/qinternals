#pragma once

#include <wil/resource.h>
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "qi/ui/dialog.h"
#include "qi/ui/text_window.h"

namespace qi::ui {

// Help > About, modal: the program icon of the theme's variant at 48 logical pixels, the title
// and version, the tagline, the project link, copyright and license, the runtime facts in a
// read-only box ("Reading..." until ShowFacts), and Licenses, Copy Details and Close (default).
// A theme switch redraws the icon variant.
class AboutDialog final : public Dialog {
 public:
  struct Callbacks {
    std::function<void()> open_link;
    std::function<void()> closed;  // OnClosed rules apply.
  };

  // `common_controls` is the Common Controls version for the facts box.
  AboutDialog(const DialogContext& context, std::wstring common_controls, Callbacks callbacks)
      : Dialog(context),
        common_controls_(std::move(common_controls)),
        callbacks_(std::move(callbacks)) {}

  // The title line, then one line per runtime fact.
  void ShowFacts(const std::vector<std::wstring>& lines);
  void SetCopyEnabled(bool enabled);
  // The text Copy Details puts on the clipboard: the title and the facts.
  [[nodiscard]] std::wstring details() const;

 private:
  void OnCreate() override;
  void Layout(const RECT& client) override;
  bool OnCommand(int id, int code) override;
  LRESULT OnNotify(LPARAM lparam) override;
  void OnThemeChanged() override;
  void OnClosing() override;
  void OnClosed() override;
  void SetIcon();
  void OpenLicenses();

  std::wstring common_controls_;
  Callbacks callbacks_;
  wil::unique_hicon icon_;
  std::unique_ptr<TextWindow> licenses_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // Expires with the dialog.
  HWND icon_control_ = nullptr;
  HWND title_ = nullptr;
  HWND tagline_ = nullptr;
  HWND link_ = nullptr;
  HWND copyright_ = nullptr;
  HWND license_ = nullptr;
  HWND facts_ = nullptr;
  HWND licenses_button_ = nullptr;
  HWND copy_ = nullptr;
  HWND close_ = nullptr;
};

}  // namespace qi::ui
