// A diagnostic, run by name with --gtest_also_run_disabled_tests: the GDI and USER counts after
// each of ten icon swaps, printed. A count that rises once and stays is an object Windows keeps;
// one that rises with every swap is a leak.

#include <gtest/gtest.h>
#include <windows.h>

#include <bit>
#include <cstdint>
#include <format>
#include <iostream>
#include <string>

#include "gdi_settle.h"
#include "gui_fixture.h"
#include "pool_gate.h"
#include "qi/common/expected.h"
#include "qi/native/text.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/ui/main_window.h"
#include "qi/ui/window.h"
#include "qi/workers/workers.h"

namespace qi::ui::test {
namespace {

using IconSwapsTest = GuiTest;

TEST_F(IconSwapsTest, DISABLED_TenSwapsPrintTheirCounts) {
  constexpr int kSwaps = 10;
  Start();
  {
    PoolGate gate(workers(), workers::Pool::kCpu, true);  // The workers become GUI threads.
    ASSERT_TRUE(Pump([&gate] { return gate.holding(); }));
  }
  const HWND window = app().window().hwnd();
  const auto swap = [this, window] {
    const std::uint64_t swaps = app().window().icon_swaps();
    const auto dpi = static_cast<int>(GetDpiForWindow(window));
    RECT frame{};
    ASSERT_NE(GetWindowRect(window, &frame), FALSE);
    static_cast<void>(SendMessageW(window, WM_DPICHANGED, static_cast<WPARAM>(MakeLParam(dpi, dpi)),
                                   std::bit_cast<LPARAM>(&frame)));
    ASSERT_TRUE(Pump([this, swaps] { return app().window().icon_swaps() == swaps + 1; }));
  };
  ASSERT_NO_FATAL_FAILURE(swap());
  Quiesce();
  static_cast<void>(SettleGdi());
  const test_support::GdiUserCountGuard guard;
  for (int i = 1; i <= kSwaps; ++i) {
    ASSERT_NO_FATAL_FAILURE(swap());
    const GdiSettle settle = SettleGdi();
    const Result<std::string> line = native::Utf16ToUtf8(
        std::format(L"swap {}: {}; {}", i, CountState(guard), SettleText(settle)));
    ASSERT_TRUE(line);
    std::cout << *line << '\n' << std::flush;
  }
}

}  // namespace
}  // namespace qi::ui::test
