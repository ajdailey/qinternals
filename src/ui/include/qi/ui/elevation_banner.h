#pragma once

#include <windows.h>

#include <functional>
#include <utility>

#include "qi/ui/dialog.h"
#include "qi/ui/metrics.h"
#include "qi/ui/window.h"

namespace qi::ui {

// The banner of an unelevated run, under the tab strip: what is unavailable, Restart as
// Administrator and Hide. It renders what it is given and forwards its buttons. UI thread only.
class ElevationBanner final : public Window {
 public:
  struct Callbacks {
    std::function<void()> restart;
    std::function<void()> hide;
  };
  ElevationBanner(const DialogContext& context, Callbacks callbacks)
      : Window(*context.dispatcher), context_(context), callbacks_(std::move(callbacks)) {}

  // Creates the banner hidden in `parent`; the caller sets its fonts and place. False on failure,
  // with no window left.
  [[nodiscard]] bool Create(HWND parent);
  void SetRestartEnabled(bool enabled);
  void SetMetrics(const Metrics& metrics);
  [[nodiscard]] int height() const noexcept { return row_ + gap_; }

  // For the GUI tests.
  [[nodiscard]] HWND text() const noexcept { return text_; }
  [[nodiscard]] HWND restart() const noexcept { return restart_; }
  [[nodiscard]] HWND hide() const noexcept { return hide_; }

 private:
  LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) override;
  void Layout();

  DialogContext context_;
  Callbacks callbacks_;
  HWND text_ = nullptr;
  HWND restart_ = nullptr;
  HWND hide_ = nullptr;
  int text_height_ = 0;
  int gap_ = 0;
  int row_ = 0;
};

}  // namespace qi::ui
