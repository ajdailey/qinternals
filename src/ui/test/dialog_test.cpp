// Dialog's close paths when a subclass throws: from OnClosing under IDCANCEL and WM_CLOSE, and
// from OnCreate inside Open. Each close leaves the owner active, and the throw paths leave the GDI
// and USER counts flat.

#include "qi/ui/dialog.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "qi/test_support/gdi_user_count_guard.h"

namespace qi::ui::test {
namespace {

constexpr SIZE kSize{.cx = 200, .cy = 100};

// A modal Dialog that throws from OnCreate or OnClosing on request and counts OnClosed.
class ThrowingDialog final : public Dialog {
 public:
  explicit ThrowingDialog(const DialogContext& context) : Dialog(context) {}
  ThrowingDialog(const ThrowingDialog&) = delete;
  ThrowingDialog& operator=(const ThrowingDialog&) = delete;
  ThrowingDialog(ThrowingDialog&&) = delete;
  ThrowingDialog& operator=(ThrowingDialog&&) = delete;
  ~ThrowingDialog() override = default;

  void ThrowOnCreate(bool value) { throw_on_create_ = value; }
  void ThrowOnClosing(bool value) { throw_on_closing_ = value; }
  [[nodiscard]] int closed() const { return closed_; }

 private:
  void OnCreate() override {
    if (throw_on_create_) {
      throw std::runtime_error("mock OnCreate");
    }
  }
  void Layout(const RECT& /*client*/) override {}
  void OnClosing() override {
    if (throw_on_closing_) {
      throw std::runtime_error("mock OnClosing");
    }
  }
  void OnClosed() override { ++closed_; }

  bool throw_on_create_ = false;
  bool throw_on_closing_ = false;
  int closed_ = 0;
};

class DialogTest : public GuiTest {
 protected:
  [[nodiscard]] DialogContext Context() {
    return {.theme = &app().theme(),
            .modals = &app().modals(),
            .busy = &app().busy(),
            .dispatcher = &dispatcher()};
  }
  [[nodiscard]] HWND owner() { return app().window().hwnd(); }
  [[nodiscard]] std::size_t Logged(const std::wstring& text) {
    const std::vector<std::wstring> lines = log().RecentLines();
    return static_cast<std::size_t>(std::ranges::count_if(
        lines, [&text](const std::wstring& line) { return line.contains(text); }));
  }

  // Activates `window` on this thread: the close that follows must hand activation to the owner,
  // which it enables before destroying the dialog.
  static void Activate(HWND window) {
    static_cast<void>(SetActiveWindow(window));
    ASSERT_EQ(GetActiveWindow(), window);
  }

  // Opens `dialog` modal over the main window, then sends `message` with `wparam` to it while
  // OnClosing throws; the dialog must close as without the throw.
  void ExpectClosedDespiteOnClosing(UINT message, WPARAM wparam) {
    ThrowingDialog dialog(Context());
    ASSERT_TRUE(dialog.Open(owner(), L"mock dialog", kSize, true, false));
    const HWND window = dialog.hwnd();
    EXPECT_EQ(IsWindowEnabled(owner()), FALSE);
    EXPECT_EQ(app().modals().registered(), std::vector<HWND>{window});
    ASSERT_NO_FATAL_FAILURE(Activate(window));
    dialog.ThrowOnClosing(true);
    static_cast<void>(SendMessageW(window, message, wparam, 0));
    EXPECT_EQ(IsWindow(window), FALSE);
    EXPECT_EQ(dialog.hwnd(), nullptr);
    EXPECT_NE(IsWindowEnabled(owner()), FALSE);
    EXPECT_EQ(GetActiveWindow(), owner());
    EXPECT_TRUE(app().modals().registered().empty());
    EXPECT_EQ(dialog.closed(), 1);
    EXPECT_EQ(Logged(L"window message failed: mock OnClosing"), 1U);
  }
};

TEST_F(DialogTest, AThrowFromOnClosingUnderCancelStillCloses) {
  Start();
  ExpectClosedDespiteOnClosing(WM_COMMAND, IDCANCEL);
}

TEST_F(DialogTest, AThrowFromOnClosingUnderTheCloseBoxStillCloses) {
  Start();
  ExpectClosedDespiteOnClosing(WM_CLOSE, 0);
}

TEST_F(DialogTest, AThrowFromOnCreateDestroysTheWindowAndRunsOnClosed) {
  Start();
  ThrowingDialog failed(Context());
  failed.ThrowOnCreate(true);
  EXPECT_THROW(static_cast<void>(failed.Open(owner(), L"mock dialog", kSize, true, false)),
               std::runtime_error);
  EXPECT_EQ(failed.hwnd(), nullptr);
  EXPECT_EQ(failed.closed(), 1);
  EXPECT_NE(IsWindowEnabled(owner()), FALSE);
  EXPECT_TRUE(app().modals().registered().empty());

  ThrowingDialog next(Context());
  ASSERT_TRUE(next.Open(owner(), L"mock dialog", kSize, true, false));
  EXPECT_EQ(app().modals().registered(), std::vector<HWND>{next.hwnd()});
  ASSERT_NO_FATAL_FAILURE(Activate(next.hwnd()));
  next.Close();
  EXPECT_EQ(next.closed(), 1);
  EXPECT_NE(IsWindowEnabled(owner()), FALSE);
  EXPECT_EQ(GetActiveWindow(), owner());
}

// A round of both throw paths after a warm-up round and the launch hold: no GDI or USER object
// left behind. Both counts of the asserted round are taken settled (SettleGdi).
TEST_F(DialogTest, TheThrowPathsLeaveGdiAndUserCountsFlat) {
  Start();
  Settle();
  for (int round = 0; round < 2; ++round) {
    const std::optional<GdiSettle> before = round == 1 ? std::optional(SettleGdi()) : std::nullopt;
    const test_support::GdiUserCountGuard guard;
    const Stall::Clock::time_point guard_at = Stall::Clock::now();
    {
      ThrowingDialog closing(Context());
      ASSERT_TRUE(closing.Open(owner(), L"mock dialog", kSize, true, false));
      closing.ThrowOnClosing(true);
      static_cast<void>(SendMessageW(closing.hwnd(), WM_COMMAND, IDCANCEL, 0));
      ASSERT_EQ(closing.hwnd(), nullptr);
    }
    {
      ThrowingDialog creating(Context());
      creating.ThrowOnCreate(true);
      EXPECT_THROW(static_cast<void>(creating.Open(owner(), L"mock dialog", kSize, true, false)),
                   std::runtime_error);
    }
    if (before) {
      const GdiSettle after = SettleGdi();
      const std::wstring settles =
          L"before: " + SettleText(*before) + L" | after: " + SettleText(after);
      RecordGdiReading(guard, guard_at);
      EXPECT_EQ(guard.GdiDelta(), 0) << settles;
      EXPECT_EQ(guard.UserDelta(), 0) << settles;
    }
  }
}

}  // namespace
}  // namespace qi::ui::test
