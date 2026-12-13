// The main window over the real shell services: its chrome, Show Log and the new-warnings marker,
// About, the busy cursor, notices, the icon cache for a DPI, and every way the window ends.

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include "qi/ui/main_window.h"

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
#include <string_view>
#include <utility>
#include <vector>

#include "gui_fixture.h"
#include "pool_gate.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/shell_controller.h"
#include "qi/settings/settings.h"
#include "qi/test_support/gdi_user_count_guard.h"
#include "qi/ui/icons.h"
#include "qi/ui/window.h"
#include "qi/workers/operation.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"
#include "stall_file.h"

namespace qi::ui::test {
namespace {

constexpr std::chrono::milliseconds kPlantedStall{150};
constexpr std::size_t kClassLength = 64;
// Long enough for an unheld facts read to land (measured: under 120 ms after About opens).
constexpr std::chrono::milliseconds kHeldRead{200};

[[nodiscard]] int IdOf(CommandId id) { return static_cast<int>(id); }

[[nodiscard]] std::wstring TextOf(HWND window) {
  const int length = GetWindowTextLengthW(window);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  text.resize(static_cast<std::size_t>(GetWindowTextW(window, text.data(), length + 1)));
  return text;
}

[[nodiscard]] UINT MenuState(HWND window, CommandId id) {
  return GetMenuState(GetMenu(window), static_cast<UINT>(id), MF_BYCOMMAND);
}

// A visible QInternals dialog of this thread owned by `owner`; null when none shows.
[[nodiscard]] HWND DialogOwnedBy(HWND owner) {
  struct Search {
    HWND owner = nullptr;
    HWND found = nullptr;
  } search{.owner = owner};
  static_cast<void>(EnumThreadWindows(
      GetCurrentThreadId(),
      [](HWND window, LPARAM data) -> BOOL {
        auto& at = *std::bit_cast<Search*>(data);
        std::array<wchar_t, kClassLength> name{};
        if (GetWindow(window, GW_OWNER) == at.owner && IsWindowVisible(window) != FALSE &&
            GetClassNameW(window, name.data(), static_cast<int>(name.size())) > 0 &&
            std::wstring_view(name.data()) == L"QInternalsDialog") {
          at.found = window;
          return FALSE;
        }
        return TRUE;
      },
      std::bit_cast<LPARAM>(&search)));
  return search.found;
}

// Spins kPlantedStall inside the main window's WM_CREATE. No CALLBACK on either hook: x64 and ARM64
// have one calling convention, and Semgrep's C++ parser stops at CALLBACK here.
LRESULT StallAtMainWindowCreate(int code, WPARAM wparam, LPARAM lparam) {
  const auto& sent = *std::bit_cast<const CWPSTRUCT*>(lparam);
  std::array<wchar_t, kClassLength> name{};
  if (code == HC_ACTION && sent.message == WM_CREATE &&
      GetClassNameW(sent.hwnd, name.data(), static_cast<int>(name.size())) > 0 &&
      std::wstring_view(name.data()) == L"QInternalsMain") {
    Spin(kPlantedStall);
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// Spins kPlantedStall before the main window's procedure gets WM_SHOWWINDOW (shown): a slow first
// show outside QInternals' handlers, as a cold GPU makes it.
LRESULT SlowMainWindowShow(int code, WPARAM wparam, LPARAM lparam) {
  const auto& sent = *std::bit_cast<const CWPSTRUCT*>(lparam);
  std::array<wchar_t, kClassLength> name{};
  if (code == HC_ACTION && sent.message == WM_SHOWWINDOW && sent.wParam != FALSE &&
      GetClassNameW(sent.hwnd, name.data(), static_cast<int>(name.size())) > 0 &&
      std::wstring_view(name.data()) == L"QInternalsMain") {
    Spin(kPlantedStall);
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// Luminance (0 to 1) above which a dark theme's text reads near white: the theme's own disabled
// text, #cccccc, is 0.8; the repainted #808080 is 0.5.
constexpr double kNearWhite = 0.65;
// The least luminance step from the button face to its text that counts as drawn text: #808080
// on the dark theme's disabled face (under 0.25, assumed).
constexpr double kDrawnText = 0.15;

// The darkest and brightest pixels' luminance in the middle half of `child`, as it painted
// (CapturedWindow); nullopt when the copy fails.
struct LuminanceRange {
  double darkest = 1;
  double brightest = 0;
};
[[nodiscard]] std::optional<LuminanceRange> TextRange(HWND child) {
  RECT part{};
  static_cast<void>(GetWindowRect(child, &part));
  const CapturedWindow captured(child);
  if (!captured.ok()) {
    return std::nullopt;
  }
  const int quarter_x = (part.right - part.left) / 4;
  const int quarter_y = (part.bottom - part.top) / 4;
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  constexpr double kChannel = 255.0;
  LuminanceRange range;
  for (int y = part.top + quarter_y; y < part.bottom - quarter_y; ++y) {
    for (int x = part.left + quarter_x; x < part.right - quarter_x; ++x) {
      const COLORREF p = captured.At(POINT{.x = x, .y = y});
      const double luminance =
          ((kRed * GetRValue(p)) + (kGreen * GetGValue(p)) + (kBlue * GetBValue(p))) / kChannel;
      range.darkest = std::min(range.darkest, luminance);
      range.brightest = std::max(range.brightest, luminance);
    }
  }
  return range;
}

// Records the process USER count's change from `users`, read before `gate` was submitted, to now
// (every worker holding and converted) as the property gui_thread_user_objects, and the pool size
// as gui_threads; returns both as text for a failure detail. The change includes any other USER
// change during the pump.
[[nodiscard]] std::wstring RecordGuiThreads(DWORD users, const PoolGate& gate) {
  const auto added =
      static_cast<std::int64_t>(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS)) -
      static_cast<std::int64_t>(users);
  ::testing::Test::RecordProperty("gui_thread_user_objects", static_cast<int>(added));
  ::testing::Test::RecordProperty("gui_threads", static_cast<int>(gate.threads()));
  return std::format(L"USER {} over {} GUI threads", added, gate.threads());
}

// Sends WM_DPICHANGED with `dpi` and the window's own frame as the suggested rectangle.
void SendDpiChange(HWND window, UINT dpi) {
  RECT frame{};
  ASSERT_NE(GetWindowRect(window, &frame), FALSE);
  const auto value = static_cast<int>(dpi);
  static_cast<void>(SendMessageW(window, WM_DPICHANGED,
                                 static_cast<WPARAM>(MakeLParam(value, value)),
                                 std::bit_cast<LPARAM>(&frame)));
}

using MainWindowTest = GuiTest;

TEST_F(MainWindowTest, TheChromeHasItsTabsToolbarMenusAndIcons) {
  Start();
  const MainWindow& window = app().window();
  EXPECT_EQ(TabCtrl_GetItemCount(window.tabs()), static_cast<int>(kTabCount));
  ASSERT_EQ(SendMessageW(window.toolbar(), TB_BUTTONCOUNT, 0, 0), static_cast<LRESULT>(kToolCount));
  for (int i = IdOf(CommandId::kOpenCapture); i <= IdOf(CommandId::kKill); ++i) {
    EXPECT_EQ(SendMessageW(window.toolbar(), TB_ISBUTTONENABLED, static_cast<WPARAM>(i), 0) != 0,
              i == IdOf(CommandId::kPauseUpdates) || i == IdOf(CommandId::kFindHandle))
        << "toolbar command " << i << ": only Pause Updates and Find Handle are implemented";
  }
  EXPECT_NE(SendMessageW(window.hwnd(), WM_GETICON, ICON_SMALL, 0), 0);
  EXPECT_NE(SendMessageW(window.hwnd(), WM_GETICON, ICON_BIG, 0), 0);
  for (const CommandId id : {CommandId::kExit, CommandId::kShowLog, CommandId::kAbout}) {
    EXPECT_EQ(MenuState(window.hwnd(), id) & MF_DISABLED, 0U) << IdOf(id);
  }
  // Ctrl+3: the Handles tab.
  Command(IdOf(CommandId::kTab3));
  ASSERT_TRUE(Pump([&window] { return TabCtrl_GetCurSel(window.tabs()) == 2; }));
}

// The toolbar shows its buttons' row, and the tab strip starts below it.
TEST_F(MainWindowTest, TheToolbarShowsItsButtonsAboveTheTabStrip) {
  Start();
  const MainWindow& window = app().window();
  RECT button{};
  ASSERT_NE(SendMessageW(window.toolbar(), TB_GETITEMRECT, 0, std::bit_cast<LPARAM>(&button)), 0);
  RECT bar{};
  RECT strip{};
  ASSERT_NE(GetWindowRect(window.toolbar(), &bar), FALSE);
  ASSERT_NE(GetWindowRect(window.tabs(), &strip), FALSE);
  EXPECT_NE(IsWindowVisible(window.toolbar()), FALSE);
  EXPECT_GT(button.bottom - button.top, 0);
  EXPECT_GE(bar.bottom - bar.top, button.bottom) << "the toolbar is laid out to its buttons";
  EXPECT_GE(strip.top, bar.bottom) << "the tab strip sits below the toolbar";
}

TEST_F(MainWindowTest, ShowLogOpensModelessWithTheRecentLines) {
  Start();
  log().Write(LogLevel::kInfo, L"test", L"mock gui line");
  Command(IdOf(CommandId::kShowLog));
  ASSERT_TRUE(Pump([this] {
    const TextWindow* log_window = app().window().log_window();
    return log_window != nullptr && log_window->text().find(L"mock gui line") != std::wstring::npos;
  }));
  EXPECT_NE(IsWindowEnabled(app().window().hwnd()), FALSE) << "Show Log is modeless";
  EXPECT_NE(SendMessageW(app().window().log_window()->hwnd(), WM_GETICON, ICON_SMALL, 0), 0);
  EXPECT_TRUE(app().log().state().enablement.enabled(controllers::LogCommand::kCopyLog));
  static_cast<void>(PostMessageW(app().window().log_window()->hwnd(), WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().log_window() == nullptr; }));
  EXPECT_FALSE(app().log().state().window_open);
}

TEST_F(MainWindowTest, ANewWarningShowsTheMarkerWhichOpensShowLog) {
  Start();
  EXPECT_EQ(IsWindowVisible(app().window().new_warnings()), FALSE);
  log().Write(LogLevel::kWarn, L"test", L"mock warning");
  ASSERT_TRUE(Pump([this] { return IsWindowVisible(app().window().new_warnings()) != FALSE; }));
  static_cast<void>(SendMessageW(app().window().new_warnings(), BM_CLICK, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().log_window() != nullptr; }));
  EXPECT_EQ(IsWindowVisible(app().window().new_warnings()), FALSE);
}

// A start whose first show is slow and whose handlers are not: no stall, no WARN line and no
// marker.
TEST_F(MainWindowTest, ASlowFirstShowRaisesNoMarker) {
  const wil::unique_hhook slow(
      SetWindowsHookExW(WH_CALLWNDPROC, &SlowMainWindowShow, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(slow);
  Start();
  Settle();
  EXPECT_EQ(dispatcher().stalls(), 0U);
  EXPECT_EQ(log().WarningCount(), 0U);
  EXPECT_FALSE(app().log().state().new_warnings);
  EXPECT_EQ(IsWindowVisible(app().window().new_warnings()), FALSE);
}

TEST_F(MainWindowTest, AboutOpensModalOverTheWindowAndFillsItsFacts) {
  Start();
  Command(IdOf(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
  const HWND about = app().window().about()->hwnd();
  EXPECT_EQ(GetWindow(about, GW_OWNER), app().window().hwnd());
  EXPECT_EQ(IsWindowEnabled(app().window().hwnd()), FALSE);
  EXPECT_TRUE(app().modals().Shown());
  EXPECT_NE(SendMessageW(about, WM_GETICON, ICON_BIG, 0), 0);
  ASSERT_TRUE(Pump([this] {
    return app().window().about()->details().find(L"Windows: ") != std::wstring::npos;
  }));
  const std::wstring details = app().window().about()->details();
  EXPECT_NE(details.find(L"Toolkit: Win32"), std::wstring::npos);
  EXPECT_NE(details.find(L"Common Controls: "), std::wstring::npos);
  EXPECT_TRUE(app().about().state().enablement.enabled(controllers::AboutCommand::kCopyDetails));
  // Escape: IDCANCEL closes it and the owner is enabled again.
  static_cast<void>(PostMessageW(about, WM_COMMAND, IDCANCEL, 0));
  ASSERT_TRUE(Pump([this] { return app().window().about() == nullptr; }));
  EXPECT_NE(IsWindowEnabled(app().window().hwnd()), FALSE);
  EXPECT_FALSE(app().modals().Shown());
}

// Licenses: modal over About with no minimize box (a minimized modal leaves About unreachable),
// and closed with About, which leaves no modal registered.
TEST_F(MainWindowTest, LicensesIsModalWithoutAMinimizeBoxAndClosesWithAbout) {
  Start();
  Command(IdOf(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
  const HWND about = app().window().about()->hwnd();
  const HWND button = FindWindowExW(about, nullptr, L"Button", L"&Licenses");
  ASSERT_NE(button, nullptr);
  static_cast<void>(SendMessageW(button, BM_CLICK, 0, 0));
  EXPECT_TRUE(Pump([about] { return DialogOwnedBy(about) != nullptr; }));
  const HWND licenses = DialogOwnedBy(about);
  // A plain branch: /analyze follows it, not an assignment inside a lambda or ASSERT_*'s return.
  if (licenses == nullptr) {
    GTEST_FAIL() << "no Licenses window";
  }
  const auto style = GetWindowLongPtrW(licenses, GWL_STYLE);
  EXPECT_EQ(style & WS_MINIMIZEBOX, 0);
  EXPECT_NE(style & WS_MAXIMIZEBOX, 0) << "resizable";
  EXPECT_EQ(IsWindowEnabled(about), FALSE);
  static_cast<void>(PostMessageW(about, WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().about() == nullptr; }));
  EXPECT_EQ(IsWindow(licenses), FALSE);
  EXPECT_EQ(app().modals().registered(), std::vector<HWND>{});
  EXPECT_NE(IsWindowEnabled(app().window().hwnd()), FALSE);
}

// Copy Details stays disabled while the facts read waits on the held I/O workers, its text drawn
// dim under Dark, and enables when the facts arrive.
TEST_F(MainWindowTest, CopyDetailsIsDisabledUntilTheFactsArrive) {
  Start(settings::ThemeSetting::kDark);
  PoolGate gate(workers(), workers::Pool::kIo);
  ASSERT_TRUE(Pump([&gate] { return gate.holding(); }));
  Command(IdOf(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
  const HWND about = app().window().about()->hwnd();
  const HWND copy = FindWindowExW(about, nullptr, L"Button", L"Copy &Details");
  ASSERT_NE(copy, nullptr);
  PumpFor(kHeldRead);
  EXPECT_FALSE(app().about().state().has_facts);
  EXPECT_EQ(IsWindowEnabled(copy), FALSE);
  const std::optional<LuminanceRange> text = TextRange(copy);
  // A plain branch: clang-tidy follows it, not ASSERT_*'s return.
  if (!text) {
    GTEST_FAIL() << "the button's pixels were not copied";
  }
  EXPECT_GT(text->brightest - text->darkest, kDrawnText) << "the button draws its text";
  EXPECT_LT(text->brightest, kNearWhite) << "the disabled text is repainted dim";
  gate.Open();
  EXPECT_TRUE(Pump([copy] { return IsWindowEnabled(copy) != FALSE; }));
  EXPECT_TRUE(app().about().state().has_facts);
}

TEST_F(MainWindowTest, TheProjectLinkOpensTheFixedUrlOnly) {
  Start();
  app().about().OpenLink();
  ASSERT_TRUE(Pump([this] { return !launcher().opened().empty(); }));
  EXPECT_EQ(launcher().opened(),
            std::vector<std::wstring>{L"https://github.com/ajdailey/qinternals"});
}

TEST_F(MainWindowTest, TheBusyCursorFollowsTheBusyCount) {
  Start();
  EXPECT_TRUE(app().busy().busy()) << "the launch hold";
  Settle();
  // Sent: the controller raises the busy count inside the command, before any result arrives.
  SendCommand(IdOf(CommandId::kSaveDiagnostics));
  ASSERT_TRUE(app().busy().busy());
  EXPECT_TRUE(app().busy().OnSetCursor(HTCLIENT));
  EXPECT_FALSE(app().busy().OnSetCursor(HTCAPTION)) << "borders keep their cursors";
  // A window a modal disabled: the busy cursor while the pointer moves, the beep on a click.
  EXPECT_TRUE(app().busy().OnSetCursor(MakeLParam(HTERROR, WM_MOUSEMOVE)));
  EXPECT_FALSE(app().busy().OnSetCursor(MakeLParam(HTERROR, WM_LBUTTONDOWN)));
  Settle();
  EXPECT_FALSE(app().busy().OnSetCursor(HTCLIENT));
  ASSERT_TRUE(app().shell().state().notice.has_value());
  EXPECT_EQ(app().shell().state().notice.value_or(controllers::Notice{}).kind,
            controllers::NoticeKind::kDiagnosticsSaved);
  EXPECT_NE(TextOf(app().window().notice()).find(L"Diagnostics saved to "), std::wstring::npos);
}

TEST_F(MainWindowTest, ANoticeDuringAModalOpensNoWindow) {
  Start();
  Command(IdOf(CommandId::kAbout));
  ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
  app().shell().Notify(controllers::NoticeKind::kLogFolderFailed, L"mock error", true);
  PumpFor(kModalRecheck);
  EXPECT_EQ(TextOf(app().window().notice()), L"Log folder not opened: mock error");
  static_cast<void>(PostMessageW(app().window().about()->hwnd(), WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([this] { return app().window().about() == nullptr; }));
}

TEST_F(MainWindowTest, OpenAndCloseLeaveGdiAndUserCountsFlat) {
  Start();
  // Warm up: the first About and Show Log create the icons' handles both keep. Both counts of the
  // asserted round are taken quiesced (no launch hold, busy operation or pending paint) and
  // settled.
  for (int round = 0; round < 2; ++round) {
    Quiesce();
    const std::optional<GdiSettle> before = round == 1 ? std::optional(SettleGdi()) : std::nullopt;
    const test_support::GdiUserCountGuard guard;
    const Stall::Clock::time_point guard_at = Stall::Clock::now();
    // The counts after each step, printed on a failure.
    std::wstring steps =
        std::format(L"{} | guard at {} us; ", before ? SettleText(*before) : L"not settled",
                    Microseconds(guard_at));
    Command(IdOf(CommandId::kShowLog));
    ASSERT_TRUE(Pump([this] { return app().window().log_window() != nullptr; }));
    steps.append(L"Show Log open: ").append(CountState(guard));
    static_cast<void>(PostMessageW(app().window().log_window()->hwnd(), WM_CLOSE, 0, 0));
    ASSERT_TRUE(Pump([this] { return app().window().log_window() == nullptr; }));
    steps.append(L"; closed: ").append(CountState(guard));
    Command(IdOf(CommandId::kAbout));
    ASSERT_TRUE(Pump([this] { return app().window().about() != nullptr; }));
    steps.append(L"; About open: ").append(CountState(guard));
    static_cast<void>(PostMessageW(app().window().about()->hwnd(), WM_CLOSE, 0, 0));
    ASSERT_TRUE(Pump([this] { return app().window().about() == nullptr; }));
    steps.append(L"; closed: ").append(CountState(guard));
    Quiesce();
    steps.append(L"; quiesced: ").append(CountState(guard));
    if (before) {
      const GdiSettle after = SettleGdi();
      steps.append(L" | ").append(SettleText(after)).append(L": ").append(CountState(guard));
      RecordGdiReading(guard, guard_at);
      EXPECT_EQ(guard.GdiDelta(), 0) << steps;
      EXPECT_EQ(guard.UserDelta(), 0) << steps;
    }
  }
}

// Planted for the stall check: 150 ms inside the main window's WM_CREATE, in App::Open's creation
// path, is one stall. App::Open run outside the timed open task counts none.
TEST_F(MainWindowTest, AStallInTheWindowCreationIsCounted) {
  const wil::unique_hhook stall(
      SetWindowsHookExW(WH_CALLWNDPROC, &StallAtMainWindowCreate, nullptr, GetCurrentThreadId()));
  ASSERT_TRUE(stall);
  Start();
  EXPECT_EQ(dispatcher().stalls(), 1U);
  EXPECT_GE(dispatcher().longest(), kPlantedStall);
  ExpectStalls(1);
}

// The start-up worker's icons, prepared for both inks; when the window's DPI gives another side,
// a worker's for that side, swapped in once (Start waits for it).
TEST_F(MainWindowTest, TheWindowUsesTheIconsLoadedAtStart) {
  Start();
  const IconCache* icons = app().window().icons();
  ASSERT_NE(icons, nullptr);
  const int side = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(app().window().hwnd()));
  EXPECT_EQ(icons->side(), side);
  EXPECT_TRUE(icons->prepared());
  EXPECT_EQ(app().window().icon_swaps(), side == start_icon_side() ? 0U : 1U)
      << "window side " << side << ", start side " << start_icon_side();
}

// WM_DPICHANGED (sent here at the window's own DPI) applies the fonts and layout at once; the new
// icon cache, built and prepared on a worker, is swapped in when it arrives.
TEST_F(MainWindowTest, ADpiChangeSwapsInAPreparedIconCache) {
  Start();
  const IconCache* before = app().window().icons();
  const std::uint64_t swaps = app().window().icon_swaps();
  SendDpiChange(app().window().hwnd(), GetDpiForWindow(app().window().hwnd()));
  EXPECT_EQ(app().window().icons(), before) << "the cache arrives through the dispatcher";
  ASSERT_TRUE(Pump([this, swaps] { return app().window().icon_swaps() == swaps + 1; }));
  const IconCache* after = app().window().icons();
  ASSERT_NE(after, nullptr);
  EXPECT_NE(after, before);
  EXPECT_TRUE(after->prepared());
  EXPECT_NE(SendMessageW(app().window().toolbar(), TB_GETIMAGELIST, 0, 0), 0);
}

// A second DPI change before the first one's cache arrives: the first result is dropped, and the
// second's side is the one swapped in.
TEST_F(MainWindowTest, ASecondDpiChangeDropsTheFirstResult) {
  Start();
  const HWND window = app().window().hwnd();
  const UINT dpi = GetDpiForWindow(window);
  const std::uint64_t results = app().window().icon_results();
  const std::uint64_t swaps = app().window().icon_swaps();
  SendDpiChange(window, dpi * 2);
  SendDpiChange(window, dpi);
  ASSERT_TRUE(Pump([this, results] { return app().window().icon_results() == results + 2; }));
  EXPECT_EQ(app().window().icon_swaps(), swaps + 1);
  ASSERT_NE(app().window().icons(), nullptr);
  EXPECT_EQ(app().window().icons()->side(), GetSystemMetricsForDpi(SM_CXSMICON, dpi));
}

// A DPI change whose cache build is still queued when the window closes: the close cancels the
// build, no result arrives, and the GDI and USER counts from the close to the build's end stay
// flat. The held CPU workers become GUI threads before the guard; the process USER count's change
// across that is recorded as gui_thread_user_objects over gui_threads.
TEST_F(MainWindowTest, ACloseBeforeTheIconsArriveLeavesCountsFlat) {
  Start();
  Quiesce();
  const std::uint64_t results = app().window().icon_results();
  const DWORD users = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
  PoolGate gate(workers(), workers::Pool::kCpu, true);
  ASSERT_TRUE(Pump([&gate] { return gate.holding(); }));
  const std::wstring gui_threads = RecordGuiThreads(users, gate);
  SendDpiChange(app().window().hwnd(), GetDpiForWindow(app().window().hwnd()));
  ASSERT_FALSE(app().window().icon_builds().empty());
  const workers::OperationHandle build = app().window().icon_builds().back();
  static_cast<void>(PostMessageW(app().window().hwnd(), WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([] { return quit(); }));
  const GdiSettle before = SettleGdi();
  const test_support::GdiUserCountGuard guard;
  const Stall::Clock::time_point guard_at = Stall::Clock::now();
  gate.Open();
  ASSERT_TRUE(Pump([&build] {
    const workers::OperationStatus status = build.status();
    return status != workers::OperationStatus::kQueued &&
           status != workers::OperationStatus::kRunning;
  }));
  const GdiSettle after = SettleGdi();
  const std::wstring detail = std::format(L"before: {} | after: {} | {}", SettleText(before),
                                          SettleText(after), gui_threads);
  EXPECT_EQ(build.status(), workers::OperationStatus::kCanceled);
  EXPECT_EQ(app().window().icon_results(), results);
  RecordGdiReading(guard, guard_at);
  EXPECT_EQ(guard.GdiDelta(), 0) << detail;
  EXPECT_EQ(guard.UserDelta(), 0) << detail;
}

// A same-side DPI change whose cache a CPU worker builds and the window swaps in, both under the
// guard: the GDI and USER counts stay flat. A first DPI change before the guard swaps in a
// worker-built cache, so the guarded swap destroys a cache built on another thread. The held CPU
// workers become GUI threads before the guard (the first build's worker already is one), so an
// object the build or the swap leaves counts and the conversion's does not. Not covered, both
// destroying the cache on the worker: a result the closed dispatcher drops, and a build stopped
// at `Quit` after it constructed its cache.
TEST_F(MainWindowTest, AnIconBuildSwappedInLeavesCountsFlat) {
  Start();
  const std::uint64_t first_swaps = app().window().icon_swaps();
  SendDpiChange(app().window().hwnd(), GetDpiForWindow(app().window().hwnd()));
  ASSERT_FALSE(app().window().icon_builds().empty());
  const workers::OperationHandle first = app().window().icon_builds().back();
  ASSERT_TRUE(Pump([this, first_swaps, &first] {
    return app().window().icon_swaps() == first_swaps + 1 &&
           first.status() == workers::OperationStatus::kSucceeded;
  }));
  Quiesce();
  const std::uint64_t swaps = app().window().icon_swaps();
  const DWORD users = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
  PoolGate gate(workers(), workers::Pool::kCpu, true);
  ASSERT_TRUE(Pump([&gate] { return gate.holding(); }));
  const std::wstring gui_threads = RecordGuiThreads(users, gate);
  const GdiSettle before = SettleGdi();
  const test_support::GdiUserCountGuard guard;
  const Stall::Clock::time_point guard_at = Stall::Clock::now();
  SendDpiChange(app().window().hwnd(), GetDpiForWindow(app().window().hwnd()));
  ASSERT_FALSE(app().window().icon_builds().empty());
  const workers::OperationHandle build = app().window().icon_builds().back();
  gate.Open();
  // The task posts its result before it ends, so the swap can come first.
  ASSERT_TRUE(Pump([this, swaps, &build] {
    return app().window().icon_swaps() == swaps + 1 &&
           build.status() == workers::OperationStatus::kSucceeded;
  }));
  const GdiSettle after = SettleGdi();
  const std::wstring detail = std::format(L"before: {} | after: {} | {}", SettleText(before),
                                          SettleText(after), gui_threads);
  ASSERT_NE(app().window().icons(), nullptr);
  EXPECT_TRUE(app().window().icons()->prepared());
  RecordGdiReading(guard, guard_at);
  EXPECT_EQ(guard.GdiDelta(), 0) << detail;
  EXPECT_EQ(guard.UserDelta(), 0) << detail;
}

// A close queued ahead of About's deferred open: the open finds the window gone and opens nothing.
TEST_F(MainWindowTest, AnOpenDeferredPastTheCloseOpensNothing) {
  Start();
  static_cast<void>(PostMessageW(app().window().hwnd(), WM_CLOSE, 0, 0));
  SendCommand(IdOf(CommandId::kAbout));
  ASSERT_TRUE(Pump([] { return quit(); }));
  EXPECT_EQ(app().window().about(), nullptr);
}

TEST_F(MainWindowTest, ExitStopsTheControllersAndEndsTheLoop) {
  Start();
  Command(IdOf(CommandId::kExit));
  ASSERT_TRUE(Pump([] { return quit(); }));
  EXPECT_EQ(app().window().hwnd(), nullptr);
  EXPECT_EQ(app().window().trigger(), workers::Trigger::kFileExit);
  EXPECT_FALSE(app().shell().state().enablement.enabled(controllers::ShellCommand::kExit));
  EXPECT_FALSE(app().log().state().enablement.enabled(controllers::LogCommand::kShowLog));
}

TEST_F(MainWindowTest, TheCloseBoxEndsTheLoopAsWindowClose) {
  Start();
  static_cast<void>(PostMessageW(app().window().hwnd(), WM_CLOSE, 0, 0));
  ASSERT_TRUE(Pump([] { return quit(); }));
  EXPECT_EQ(app().window().trigger(), workers::Trigger::kWindowClose);
}

TEST_F(MainWindowTest, EndSessionRunsTheShutdownBeforeItReturns) {
  Start();
  static_cast<void>(SendMessageW(app().window().hwnd(), WM_ENDSESSION, TRUE, 0));
  EXPECT_EQ(end_sessions(), std::vector<workers::Trigger>{workers::Trigger::kEndSession});
  EXPECT_FALSE(app().shell().state().enablement.enabled(controllers::ShellCommand::kExit));
}

}  // namespace
}  // namespace qi::ui::test
