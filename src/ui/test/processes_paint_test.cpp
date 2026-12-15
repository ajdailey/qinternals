// The Processes tab with 2,000 rows: the paint time of scroll steps and of updates, the count
// messages an update sends, and the GDI and USER counts over theme switches with the list filled.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <gtest/gtest.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gdi_settle.h"
#include "gui_fixture.h"
#include "mock_processes.h"
#include "processes_tab_fixture.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/ui/main_window.h"

namespace qi::ui::test {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds kPaintLimit{100};

// The time inside the page's LVN_GETDISPINFOW: the list sends each on this thread, so the two hooks
// below see both its ends.
struct DisplayInfoTime {
  Clock::time_point start;
  Clock::duration total{};
  std::uint64_t calls = 0;
};
[[nodiscard]] DisplayInfoTime& TheDisplayInfoTime() {
  static DisplayInfoTime time;
  return time;
}
[[nodiscard]] bool AsksDisplayInfo(UINT message, LPARAM lparam) {
  return message == WM_NOTIFY && std::bit_cast<const NMHDR*>(lparam)->code == LVN_GETDISPINFOW;
}
// No CALLBACK on either hook: x64 and ARM64 have one calling convention, and Semgrep's C++ parser
// stops at CALLBACK here.
LRESULT DisplayInfoStarts(int code, WPARAM wparam, LPARAM lparam) {
  const auto& sent = *std::bit_cast<const CWPSTRUCT*>(lparam);
  if (code == HC_ACTION && AsksDisplayInfo(sent.message, sent.lParam)) {
    TheDisplayInfoTime().start = Clock::now();
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}
LRESULT DisplayInfoEnds(int code, WPARAM wparam, LPARAM lparam) {
  const auto& sent = *std::bit_cast<const CWPRETSTRUCT*>(lparam);
  if (code == HC_ACTION && AsksDisplayInfo(sent.message, sent.lParam)) {
    TheDisplayInfoTime().total += Clock::now() - TheDisplayInfoTime().start;
    ++TheDisplayInfoTime().calls;
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// The LVM_SETITEMCOUNT messages sent to `list` while the hook is set.
struct CountMessages {
  HWND list = nullptr;
  int sent = 0;
};
[[nodiscard]] CountMessages& TheCountMessages() {
  static CountMessages messages;
  return messages;
}
LRESULT CountMessageSent(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto& sent = *std::bit_cast<const CWPSTRUCT*>(lparam);
    if (sent.message == LVM_SETITEMCOUNT && sent.hwnd == TheCountMessages().list) {
      ++TheCountMessages().sent;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

using ProcessesPaintTest = ProcessesTabTest;

// An update with the row count unchanged repaints the list without LVM_SETITEMCOUNT, which can
// wait for the GPU; one with another count sends it once.
TEST_F(ProcessesPaintTest, OnlyARowCountChangeSendsTheCount) {
  StartWith(ManyMockProcesses(kManyRows, L""));
  const int rows = RowCount();
  TheCountMessages() = {.list = list(), .sent = 0};
  const wil::unique_hhook hook(
      SetWindowsHookExW(WH_CALLWNDPROC, &CountMessageSent, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(hook);
  const std::shared_ptr<const snapshot::ArrangedRows> shown = page().rows();
  TakeSnapshot();
  EXPECT_NE(page().rows(), shown);
  EXPECT_EQ(RowCount(), rows);
  EXPECT_EQ(TheCountMessages().sent, 0);
  processes().Set(ManyMockProcesses(kManyRows + 1, L""));  // An exiting row stays one update.
  TakeSnapshot();
  EXPECT_EQ(RowCount(), rows + 1);
  EXPECT_EQ(TheCountMessages().sent, 1);
}

// Each scroll step is timed through its paint, the list updating every 200 ms; a step over the
// limit fails with its number and times.
TEST_F(ProcessesPaintTest, ScrollStepsStayUnder100Ms) {
  StartWith(ManyMockProcesses(kManyRows, L""));
  app().processes().ToggleHeatmap();
  StartTimer(2 * kUpdateTimer);
  DisplayInfoTime& handler = TheDisplayInfoTime();
  const wil::unique_hhook before(
      SetWindowsHookExW(WH_CALLWNDPROC, &DisplayInfoStarts, nullptr, GetCurrentThreadId()));
  const wil::unique_hhook after(
      SetWindowsHookExW(WH_CALLWNDPROCRET, &DisplayInfoEnds, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(before && after);

  RECT row{};
  ASSERT_NE(ListView_GetItemRect(list(), 0, &row, LVIR_BOUNDS), FALSE);
  const int step = 3 * (row.bottom - row.top);
  const auto ms = [](Clock::duration time) {
    return std::chrono::duration<double, std::milli>(time).count();
  };
  std::wstring slow;
  Clock::duration longest{};
  int steps = 0;
  const std::uint64_t takes = processes().takes();
  while (ListView_GetTopIndex(list()) + ListView_GetCountPerPage(list()) < RowCount() &&
         std::cmp_less(steps, kManyRows)) {
    handler = {};
    const Clock::time_point start = Clock::now();
    static_cast<void>(ListView_Scroll(list(), 0, step));
    const Clock::time_point scrolled = Clock::now();
    static_cast<void>(UpdateWindow(list()));
    const Clock::duration total = Clock::now() - start;
    longest = std::max(longest, total);
    if (total > kPaintLimit) {
      slow.append(std::format(
          L"step {}: {:.1f} ms, scroll {:.1f} ms, paint {:.1f} ms, {} LVN_GETDISPINFOW in {:.1f} "
          L"ms; ",
          steps, ms(total), ms(scrolled - start), ms(total - (scrolled - start)), handler.calls,
          ms(handler.total)));
    }
    ++steps;
    static_cast<void>(Pump([] { return true; }));
  }
  EXPECT_EQ(slow, L"");
  EXPECT_GT(steps, 100);
  RecordProperty("scroll_steps", steps);
  RecordProperty(
      "longest_scroll_step_us",
      static_cast<int>(std::chrono::duration_cast<std::chrono::microseconds>(longest).count()));
  RecordProperty("snapshots_during_scroll", static_cast<int>(processes().takes() - takes));
}

// 2,000 rows replaced at every tick: no UI task stalls (the fixture's check), and no paint of the
// updated list passes the limit.
TEST_F(ProcessesPaintTest, AmbientUpdatesStayUnder100Ms) {
  constexpr int kUpdates = 20;
  StartWith(ManyMockProcesses(kManyRows, L""));
  StartTimer(kUpdateTimer);
  std::chrono::milliseconds longest{};
  std::shared_ptr<const snapshot::ArrangedRows> shown = page().rows();
  for (int i = 0; i < kUpdates; ++i) {
    ASSERT_TRUE(Pump([this, &shown] { return page().rows() != shown; }));
    shown = page().rows();
    const Clock::time_point start = Clock::now();
    static_cast<void>(UpdateWindow(list()));
    longest = std::max(longest,
                       std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start));
  }
  EXPECT_LE(longest, kPaintLimit);
  RecordProperty("longest_update_paint_ms", static_cast<int>(longest.count()));
}

// The list filled and its icons loaded before the guard: the icons were read on I/O workers, which
// are GUI threads since, and copied into the image list on this thread; each switch repaints the
// rows, replaces the generic icon in the list with the cached one of the other ink, and creates
// nothing that stays.
TEST_F(ProcessesPaintTest, FiftySwitchesWithThePopulatedTabLeaveCountsFlat) {
  constexpr int kSwitches = 50;
  constexpr std::chrono::milliseconds kDeferred{20};
  std::array<wchar_t, MAX_PATH> system{};
  ASSERT_GT(GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size())), 0U);
  StartWith(ManyMockProcesses(kManyRows, std::format(L"{}\\cmd.exe", system.data())));
  ASSERT_TRUE(Pump([this] { return page().icons().entries() == 1; }));
  EXPECT_GT(page().icons().IndexOf(std::format(L"{}\\cmd.exe", system.data())), 0);
  const auto switch_to = [this, kDeferred](bool dark) {
    Command(static_cast<int>(dark ? CommandId::kThemeDark : CommandId::kThemeLight));
    ASSERT_TRUE(Pump([this, dark] { return app().theme().dark() == dark; }));
    PumpFor(kDeferred);
  };
  ASSERT_NO_FATAL_FAILURE(switch_to(true));
  ASSERT_NO_FATAL_FAILURE(switch_to(false));
  Quiesce();
  const GdiSettle before = SettleGdi();
  // Each thread list is read where the counts hold still around it, so a GUI thread that ends
  // between a list and a count reading is seen by both or by neither.
  constexpr int kTries = 5;
  auto guard = std::make_unique<test_support::GdiUserCountGuard>();
  GuiThreadList threads_at_guard = GuiThreads();
  for (int i = 1; i < kTries && (guard->UserDelta() != 0 || guard->GdiDelta() != 0); ++i) {
    guard = std::make_unique<test_support::GdiUserCountGuard>();
    threads_at_guard = GuiThreads();
  }
  const test_support::GdiUserCountGuard& counts = *guard;
  const Stall::Clock::time_point guard_at = Stall::Clock::now();
  for (int i = 0; i < kSwitches; ++i) {
    ASSERT_NO_FATAL_FAILURE(switch_to(i % 2 == 0));
  }
  Quiesce();
  const GdiSettle after = SettleGdi();
  RecordGdiReading(counts, guard_at);
  std::optional<std::int64_t> gdi;
  std::optional<std::int64_t> user;
  GuiThreadList threads_now;
  std::vector<GuiThreadRecord> ended;
  for (int i = 0; i < kTries; ++i) {
    gdi = counts.GdiDelta();
    user = counts.UserDelta();
    threads_now = GuiThreads();
    ended = EndedGuiThreads(threads_at_guard);
    if (counts.GdiDelta() == gdi && counts.UserDelta() == user) {
      break;
    }
  }
  const std::wstring detail =
      std::format(L"before: {} | after: {} | {} | {}", SettleText(before), SettleText(after),
                  CountState(counts), GuiThreadsText(threads_at_guard, threads_now, ended));
  EXPECT_EQ(gdi, 0) << detail;
  // A USER change of -N with GDI flat is discounted when exactly N GUI threads ended, none a qi-
  // thread or one starting in this executable. Observed in a Release run: USER -1 beside GUI
  // threads 7 -> 6. Assumed: a thread the system created, ended on an idle timeout.
  EXPECT_TRUE(user == 0 || UserChangeFromEndedThreads(gdi, user, ended)) << detail;
  // A GUI thread that ended released its USER object inside the window (Assumed: one each).
  if (user && !ended.empty()) {
    EXPECT_EQ(*user + static_cast<std::int64_t>(ended.size()), 0) << detail;
  }
}

}  // namespace
}  // namespace qi::ui::test
