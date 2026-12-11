#include "qi/ui/redraw_pause.h"

#include <windows.h>

namespace qi::ui {

RedrawPause::RedrawPause(HWND window) noexcept
    : window_((GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) != 0 ? window : nullptr) {
  if (window_ != nullptr) {
    static_cast<void>(SendMessageW(window_, WM_SETREDRAW, FALSE, 0));
  }
}

RedrawPause::~RedrawPause() {
  if (window_ != nullptr) {
    static_cast<void>(SendMessageW(window_, WM_SETREDRAW, TRUE, 0));
    static_cast<void>(RedrawWindow(window_, nullptr, nullptr,
                                   RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN));
  }
}

}  // namespace qi::ui
