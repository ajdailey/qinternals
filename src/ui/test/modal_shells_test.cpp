// ModalShells over plain windows: the owner a modal takes, WhenClear and WhenReachable waiting
// for the modals that block them, and ModalStackingCheck reporting a planted unowned window over a
// modal and a planted unreachable disabled window.

#include "qi/ui/modal_shells.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <string>
#include <vector>

#include "gui_fixture.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/ui/win32_dispatcher.h"

namespace qi::ui::test {
namespace {

constexpr SIZE kSize{.cx = 200, .cy = 100};

// A top-level window of the predefined static class owned by `owner`, shown without activation.
[[nodiscard]] wil::unique_hwnd TopLevel(HWND owner, bool show = true) {
  wil::unique_hwnd window(
      CreateWindowExW(0, L"STATIC", L"mock window", WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0,
                      kSize.cx, kSize.cy, owner, nullptr, GetModuleHandleW(nullptr), nullptr));
  if (show) {
    static_cast<void>(ShowWindow(window.get(), SW_SHOWNOACTIVATE));
  }
  return window;
}

class ModalShellsTest : public ::testing::Test {
 protected:
  test_support::RecordingLogSink log_;
  Win32Dispatcher dispatcher_{log_};
  ModalShells modals_{dispatcher_};
};

TEST_F(ModalShellsTest, TheOwnerIsTheInnermostVisibleModal) {
  const wil::unique_hwnd main = TopLevel(nullptr);
  EXPECT_EQ(modals_.Owner(main.get()), main.get());
  const wil::unique_hwnd outer = TopLevel(main.get());
  modals_.Opened(outer.get());
  const wil::unique_hwnd inner = TopLevel(outer.get());
  modals_.Opened(inner.get());
  EXPECT_EQ(modals_.Owner(main.get()), inner.get());
  EXPECT_TRUE(OwnerChain(inner.get()).Contains(main.get()));
  static_cast<void>(ShowWindow(inner.get(), SW_HIDE));
  EXPECT_EQ(modals_.Owner(main.get()), outer.get()) << "a hidden modal owns nothing";
  static_cast<void>(ShowWindow(inner.get(), SW_SHOWNOACTIVATE));
  static_cast<void>(ShowWindow(inner.get(), SW_SHOWMINNOACTIVE));
  EXPECT_EQ(modals_.Owner(main.get()), outer.get()) << "a minimized modal owns nothing";
  modals_.Closed(inner.get());
  modals_.Closed(outer.get());
  EXPECT_FALSE(modals_.Shown());
}

TEST_F(ModalShellsTest, WhenClearWaitsUntilNoModalShows) {
  const wil::unique_hwnd main = TopLevel(nullptr);
  const wil::unique_hwnd modal = TopLevel(main.get());
  modals_.Opened(modal.get());
  bool ran = false;
  modals_.WhenClear([&ran] { ran = true; });
  PumpFor(kModalRecheck * 2);
  EXPECT_FALSE(ran);
  modals_.Closed(modal.get());
  ASSERT_TRUE(Pump([&ran] { return ran; }));
}

TEST_F(ModalShellsTest, WhenReachableRunsOverTheWindowsOwnModalsOnly) {
  const wil::unique_hwnd main = TopLevel(nullptr);
  const wil::unique_hwnd other = TopLevel(nullptr);
  const wil::unique_hwnd modal = TopLevel(main.get());
  modals_.Opened(modal.get());
  bool own = false;
  bool blocked = false;
  modals_.WhenReachable(main.get(), [&own] { own = true; });
  EXPECT_TRUE(own) << "a modal the window owns does not hold it";
  modals_.WhenReachable(other.get(), [&blocked] { blocked = true; });
  PumpFor(kModalRecheck * 2);
  EXPECT_FALSE(blocked);
  static_cast<void>(ShowWindow(modal.get(), SW_HIDE));
  ASSERT_TRUE(Pump([&blocked] { return blocked; }));
  modals_.Closed(modal.get());
}

// Planted for ModalStackingCheck: an unowned window shown over a modal, recorded at the show
// though the modal closes before the loop runs again, and a disabled window whose modal is gone.
TEST_F(ModalShellsTest, ModalStackingCheckReportsPlantedViolations) {
  const wil::unique_hwnd main = TopLevel(nullptr);
  ModalStackingCheck check(modals_);
  const wil::unique_hwnd modal = TopLevel(main.get());
  modals_.Opened(modal.get());
  static_cast<void>(EnableWindow(main.get(), FALSE));
  EXPECT_EQ(check.End(), std::vector<std::wstring>{}) << "a modal over its disabled owner";

  const wil::unique_hwnd unowned = TopLevel(nullptr);
  modals_.Closed(modal.get());
  static_cast<void>(ShowWindow(modal.get(), SW_HIDE));
  const std::vector<std::wstring> violations = check.End();
  ASSERT_EQ(violations.size(), 2U);
  EXPECT_TRUE(violations.at(0).starts_with(L"shown over a modal, not owned by it: Static"));
  EXPECT_TRUE(violations.at(1).starts_with(L"disabled with no reachable window it owns: Static"));
  static_cast<void>(EnableWindow(main.get(), TRUE));
}

}  // namespace
}  // namespace qi::ui::test
