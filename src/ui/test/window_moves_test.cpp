// Child windows moved in one step, a window that is gone left out.

#include "qi/ui/window_moves.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <bit>
#include <vector>

#include "qi/test_support/gdi_user_count_guard.h"

namespace qi::ui::test {
namespace {

constexpr SIZE kParentSize{.cx = 300, .cy = 200};
constexpr RECT kFirstPlace{.left = 10, .top = 20, .right = 110, .bottom = 50};
constexpr RECT kSecondPlace{.left = 120, .top = 20, .right = 160, .bottom = 90};

// The WM_WINDOWPOSCHANGING and WM_WINDOWPOSCHANGED messages sent, in order.
[[nodiscard]] std::vector<UINT>& TheMessages() {
  static std::vector<UINT> messages;
  return messages;
}
// No CALLBACK: x64 and ARM64 have one calling convention, and Semgrep's C++ parser stops at
// CALLBACK here.
LRESULT RecordMoves(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const UINT message = std::bit_cast<const CWPSTRUCT*>(lparam)->message;
    if (message == WM_WINDOWPOSCHANGING || message == WM_WINDOWPOSCHANGED) {
      TheMessages().push_back(message);
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

class WindowMovesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    parent_.reset(CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, kParentSize.cx, kParentSize.cy,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr));
    ASSERT_TRUE(parent_);
    first_ = Child();
    second_ = Child();
    ASSERT_NE(first_, nullptr);
    ASSERT_NE(second_, nullptr);
  }
  [[nodiscard]] HWND Child() const {
    return CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent_.get(),
                           nullptr, GetModuleHandleW(nullptr), nullptr);
  }
  void ExpectAt(HWND child, const RECT& place) const {
    RECT rect{};
    ASSERT_NE(GetWindowRect(child, &rect), FALSE);
    POINT origin{};
    ASSERT_NE(ClientToScreen(parent_.get(), &origin), FALSE);
    static_cast<void>(OffsetRect(&rect, -origin.x, -origin.y));
    EXPECT_NE(EqualRect(&rect, &place), FALSE)
        << rect.left << "," << rect.top << " to " << rect.right << "," << rect.bottom;
  }
  [[nodiscard]] HWND first() const noexcept { return first_; }
  [[nodiscard]] HWND second() const noexcept { return second_; }

 private:
  wil::unique_hwnd parent_;
  HWND first_ = nullptr;
  HWND second_ = nullptr;
};

TEST_F(WindowMovesTest, EachWindowGoesToItsPlace) {
  WindowMoves moves;
  moves.Add(first(), kFirstPlace);
  moves.Add(second(), kSecondPlace);
  moves.Apply();
  ExpectAt(first(), kFirstPlace);
  ExpectAt(second(), kSecondPlace);
}

// Moved one by one, the first window has its WM_WINDOWPOSCHANGED before the second one's
// WM_WINDOWPOSCHANGING.
TEST_F(WindowMovesTest, TheWindowsMoveInOneStep) {
  WindowMoves moves;
  moves.Add(first(), kFirstPlace);
  moves.Add(second(), kSecondPlace);
  TheMessages().clear();
  const wil::unique_hhook hook(
      SetWindowsHookExW(WH_CALLWNDPROC, &RecordMoves, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(hook);
  moves.Apply();
  EXPECT_EQ(TheMessages(), (std::vector<UINT>{WM_WINDOWPOSCHANGING, WM_WINDOWPOSCHANGING,
                                              WM_WINDOWPOSCHANGED, WM_WINDOWPOSCHANGED}));
}

// No call frees a batch Windows refused, so a window that is gone must not reach one.
TEST_F(WindowMovesTest, AHundredMovesWithAWindowThatIsGoneLeaveTheCountsFlat) {
  constexpr int kRounds = 100;
  const HWND gone = Child();
  ASSERT_NE(DestroyWindow(gone), FALSE);
  WindowMoves moves;
  moves.Add(first(), kFirstPlace);
  moves.Add(gone, kFirstPlace);
  moves.Add(second(), kSecondPlace);
  moves.Apply();
  const test_support::GdiUserCountGuard guard;
  for (int i = 0; i < kRounds; ++i) {
    moves.Apply();
  }
  EXPECT_EQ(guard.GdiDelta(), 0);
  EXPECT_EQ(guard.UserDelta(), 0);
}

TEST_F(WindowMovesTest, AWindowThatIsGoneLeavesTheOthersMoved) {
  const HWND gone = Child();
  ASSERT_NE(DestroyWindow(gone), FALSE);
  WindowMoves moves;
  moves.Add(first(), kFirstPlace);
  moves.Add(gone, kFirstPlace);
  moves.Add(second(), kSecondPlace);
  moves.Apply();
  ExpectAt(first(), kFirstPlace);
  ExpectAt(second(), kSecondPlace);
}

}  // namespace
}  // namespace qi::ui::test
