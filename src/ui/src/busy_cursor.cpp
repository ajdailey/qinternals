#include "qi/ui/busy_cursor.h"

#include <windows.h>

#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "qi/ui/window.h"

namespace qi::ui {
namespace {

constexpr int kHighWordShift = 16;
constexpr LPARAM kLowWord = 0xFFFF;

}  // namespace

BusyCursor::~BusyCursor() {
  for (const std::uintptr_t timer : timers_) {
    dispatcher_->Cancel(timer);
  }
}

void BusyCursor::SetCount(std::size_t count) {
  const bool was = busy();
  count_ = count;
  if (busy() != was) {
    Refresh();
  }
}

void BusyCursor::Hold(std::chrono::milliseconds duration) {
  const bool was = busy();
  auto id = std::make_shared<std::uintptr_t>(0);
  *id = dispatcher_->After(duration, L"busy hold", [this, id] {
    std::erase(timers_, *id);
    const bool before = busy();
    --holds_;
    if (busy() != before) {
      Refresh();
    }
  });
  if (*id == 0) {
    return;  // Closed: no hold.
  }
  timers_.push_back(*id);
  ++holds_;
  if (busy() != was) {
    Refresh();
  }
}

bool BusyCursor::OnSetCursor(LPARAM lparam) const {
  const auto hit = static_cast<std::int16_t>(lparam & kLowWord);
  const auto mouse = static_cast<UINT>((lparam >> kHighWordShift) & kLowWord);
  // A window a modal disabled reports HTERROR; a click there keeps DefWindowProcW's beep.
  if (!busy() || (hit != HTCLIENT && (hit != HTERROR || mouse != WM_MOUSEMOVE))) {
    return false;
  }
  static_cast<void>(SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING)));
  return true;
}

void BusyCursor::Refresh() {
  POINT point{};
  if (GetCursorPos(&point) == 0) {
    return;
  }
  const HWND window = WindowFromPoint(point);
  if (window == nullptr || GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()) {
    return;
  }
  const LRESULT hit = SendMessageW(window, WM_NCHITTEST, 0, MakeLParam(point.x, point.y));
  static_cast<void>(SendMessageW(window, WM_SETCURSOR, std::bit_cast<WPARAM>(window),
                                 MakeLParam(static_cast<int>(hit), WM_MOUSEMOVE)));
}

}  // namespace qi::ui
