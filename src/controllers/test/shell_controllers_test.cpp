// ShellController, LogController and AboutController on a ManualDispatcher with fake services and
// views: the theme and the app mode, notices, the log commands and the marker, About, the busy and
// background counts on every exit path, stale generations, shutdown step 1, and calls off the
// controller thread.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "qi/common/error.h"
#include "qi/controllers/about_controller.h"
#include "qi/controllers/log_controller.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/shell_controller.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using services::ThemeChoice;

constexpr std::uint32_t kErrorAccessDenied = 5;

[[nodiscard]] Error Denied() { return Error::Win32(kErrorAccessDenied, L"mock operation"); }
[[nodiscard]] Error Canceled() { return Error::Win32(services::kErrorCancelled, L"canceled"); }

template <typename State, typename Command, std::size_t N>
[[nodiscard]] std::vector<bool> EnabledOf(const State& state) {
  std::vector<bool> enabled;
  enabled.reserve(N);
  for (std::size_t i = 0; i < N; ++i) {
    enabled.push_back(state.enablement.enabled(static_cast<Command>(i)));
  }
  return enabled;
}

class ShellControllersTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] ThreadCheck& check() noexcept { return check_; }
  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
};

TEST_F(ShellControllersTest, SystemReadsTheAppModeAsBackgroundWork) {
  FakeSettingsService service(check(), ThemeChoice::kSystem);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  ASSERT_TRUE(service.app_mode().pending());
  EXPECT_FALSE(service.app_mode().raises_busy());
  EXPECT_EQ(controller.state().background_count, 1U);
  EXPECT_EQ(controller.state().busy_count, 0U);
  EXPECT_FALSE(controller.state().dark);

  ASSERT_TRUE(service.app_mode().Complete(dispatcher(), true));
  static_cast<void>(dispatcher().Drain());
  EXPECT_TRUE(controller.state().dark);
  EXPECT_EQ(controller.state().theme, ThemeChoice::kSystem);
  EXPECT_EQ(controller.state().background_count, 0U);
}

TEST_F(ShellControllersTest, LightAndDarkReadNoAppModeAndSelectionSaves) {
  FakeSettingsService service(check(), ThemeChoice::kDark);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  EXPECT_FALSE(service.app_mode().pending());
  EXPECT_TRUE(controller.state().dark);

  controller.SelectTheme(ThemeChoice::kLight);
  EXPECT_FALSE(controller.state().dark);
  controller.AppModeChanged();
  EXPECT_FALSE(service.app_mode().pending()) << "Light follows no app mode";
  controller.SelectTheme(ThemeChoice::kLight);
  controller.SelectTheme(ThemeChoice::kSystem);
  EXPECT_EQ(service.saved(), (std::vector<ThemeChoice>{ThemeChoice::kLight, ThemeChoice::kSystem}));
  EXPECT_TRUE(service.app_mode().pending());
}

// A save that throws leaves the choice unchanged, so the same choice can be made again.
TEST_F(ShellControllersTest, AThrowingSaveLeavesTheChoiceToRepeat) {
  FakeSettingsService service(check(), ThemeChoice::kLight);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  service.FailNextSave();
  EXPECT_THROW(controller.SelectTheme(ThemeChoice::kDark), std::bad_alloc);
  EXPECT_FALSE(controller.state().dark);
  controller.SelectTheme(ThemeChoice::kDark);
  EXPECT_TRUE(controller.state().dark);
  EXPECT_EQ(service.saved(), std::vector<ThemeChoice>{ThemeChoice::kDark});
}

TEST_F(ShellControllersTest, AnAppModeChangeRereadsAndTheStaleReadIsDropped) {
  FakeSettingsService service(check(), ThemeChoice::kSystem);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  ASSERT_TRUE(service.app_mode().Complete(dispatcher(), true));  // Posted, not yet run.
  controller.AppModeChanged();
  EXPECT_EQ(service.app_mode().cancels(), 1);
  static_cast<void>(dispatcher().Drain());
  EXPECT_FALSE(controller.state().dark) << "the first read is stale";
  ASSERT_TRUE(service.app_mode().Complete(dispatcher(), false));
  static_cast<void>(dispatcher().Drain());
  EXPECT_FALSE(controller.state().dark);
  EXPECT_EQ(controller.state().background_count, 0U);

  controller.AppModeChanged();
  EXPECT_EQ(controller.state().background_count, 1U) << "the reread shows at once";
  ASSERT_TRUE(service.app_mode().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  EXPECT_FALSE(controller.state().dark) << "a failed read keeps the last mode";
  EXPECT_EQ(controller.state().background_count, 0U);
}

TEST_F(ShellControllersTest, WithoutTheDarkModeInterfacesOnlyLightIsOffered) {
  FakeSettingsService service(check(), ThemeChoice::kDark);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = false, .elevated = true});
  controller.Start();
  const ShellState& state = controller.state();
  EXPECT_EQ(state.theme, ThemeChoice::kLight);
  EXPECT_FALSE(state.dark);
  EXPECT_TRUE(state.enablement.enabled(ShellCommand::kThemeLight));
  EXPECT_FALSE(state.enablement.enabled(ShellCommand::kThemeDark));
  EXPECT_FALSE(state.enablement.enabled(ShellCommand::kThemeSystem));
  ASSERT_TRUE(state.notice.has_value());
  EXPECT_EQ(state.notice.value_or(Notice{}).kind, NoticeKind::kDarkUnavailable);
  controller.SelectTheme(ThemeChoice::kDark);
  EXPECT_FALSE(controller.state().dark);
  EXPECT_TRUE(service.saved().empty());
}

TEST_F(ShellControllersTest, ANoticeIsReplacedAndDismissedBySerial) {
  FakeSettingsService service(check(), ThemeChoice::kLight);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  controller.Notify(NoticeKind::kDiagnosticsSaved, L"C:\\mock\\a.zip", false);
  ASSERT_TRUE(controller.state().notice.has_value());
  const std::uint64_t first = controller.state().notice.value_or(Notice{}).serial;
  controller.Notify(NoticeKind::kLogFolderFailed, L"mock error", true);
  controller.DismissNotice(first);
  ASSERT_TRUE(controller.state().notice.has_value()) << "the later notice stays";
  const Notice later = controller.state().notice.value_or(Notice{});
  EXPECT_EQ(later.kind, NoticeKind::kLogFolderFailed);
  EXPECT_TRUE(later.warning);
  controller.DismissNotice(later.serial);
  EXPECT_FALSE(controller.state().notice);
}

TEST_F(ShellControllersTest, AFailedSaveIsANoticeThatTheNextSaveClears) {
  FakeSettingsService service(check(), ThemeChoice::kLight);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  // The watch does not depend on the dark-mode interfaces.
  ShellController controller(service, restart, files, view,
                             {.dark_available = false, .elevated = true});
  controller.Start();
  const auto after = [&](const services::SaveState& state) {
    service.PostSave(dispatcher(), state);
    static_cast<void>(dispatcher().Drain());
    return controller.state().notice;
  };
  const Notice unsaved = after({.error = Denied()}).value_or(Notice{});
  EXPECT_EQ(unsaved.kind, NoticeKind::kSettingsUnsaved);
  EXPECT_TRUE(unsaved.warning);
  EXPECT_EQ(unsaved.detail, Denied().ToString());
  EXPECT_FALSE(after({}).has_value());

  EXPECT_EQ(after({.error = Denied(), .for_the_run = true}).value_or(Notice{}).kind,
            NoticeKind::kSettingsUnsavable);
  const Notice unusable =
      after({.for_the_run = true, .unusable_folder = L"C:\\mock local"}).value_or(Notice{});
  EXPECT_EQ(unusable.kind, NoticeKind::kSettingsFolderUnusable);
  EXPECT_TRUE(unusable.warning);
  EXPECT_EQ(unusable.detail, L"C:\\mock local");
  const Notice not_opened =
      after({.error = Denied(), .for_the_run = true, .unusable_folder = L"C:\\mock local"})
          .value_or(Notice{});
  EXPECT_EQ(not_opened.kind, NoticeKind::kSettingsFolderNotOpened);
  EXPECT_EQ(not_opened.detail, Denied().ToString());
  controller.Notify(NoticeKind::kLogFolderFailed, L"mock error", true);
  EXPECT_EQ(after({}).value_or(Notice{}).kind, NoticeKind::kLogFolderFailed)
      << "another notice stays";

  service.PostSave(dispatcher(), {.error = Denied()});
  controller.Stop();
  EXPECT_EQ(service.saves_stops(), 1);
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(controller.state().notice.value_or(Notice{}).kind, NoticeKind::kLogFolderFailed);
}

TEST_F(ShellControllersTest, ExitClosesTheWindowAndStopDisablesEveryShellCommand) {
  FakeSettingsService service(check(), ThemeChoice::kSystem);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  // Exit, the three themes, Find Handle or DLL and Open File Location on; the other toolbar
  // commands wait for their batches.
  std::vector<bool> expected(kShellCommandCount, false);
  expected.at(0) = expected.at(1) = expected.at(2) = expected.at(3) = true;
  expected.at(static_cast<std::size_t>(ShellCommand::kFindHandle)) = true;
  expected.at(static_cast<std::size_t>(ShellCommand::kOpenFileLocation)) = true;
  EXPECT_EQ((EnabledOf<ShellState, ShellCommand, kShellCommandCount>(controller.state())),
            expected);
  controller.Exit();
  EXPECT_EQ(view.closes(), 1);

  ASSERT_TRUE(service.app_mode().Complete(dispatcher(), true));
  controller.Stop();
  controller.Stop();
  EXPECT_EQ(service.app_mode().cancels(), 1);
  const std::size_t published = view.states().size();
  static_cast<void>(dispatcher().Drain());
  controller.Exit();
  controller.SelectTheme(ThemeChoice::kDark);
  controller.Notify(NoticeKind::kAboutFailed, L"late", true);
  EXPECT_EQ(view.closes(), 1);
  EXPECT_EQ(view.states().size(), published) << "Stop publishes last";
  EXPECT_EQ((EnabledOf<ShellState, ShellCommand, kShellCommandCount>(controller.state())),
            std::vector<bool>(kShellCommandCount, false));
}

// One at a time and busy; a failure is a warning notice, and nothing is applied after Stop.
TEST_F(ShellControllersTest, OpenFileLocationIsBusyAndAFailureIsANotice) {
  FakeSettingsService service(check(), ThemeChoice::kLight);
  FakeShellView view(check());
  FakeRestartService restart(check());
  FakeFileService files(check());
  ShellController controller(service, restart, files, view,
                             {.dark_available = true, .elevated = true});
  controller.Start();
  const auto enabled = [&controller] {
    return controller.state().enablement.enabled(ShellCommand::kOpenFileLocation);
  };
  controller.OpenFileLocation({});
  EXPECT_TRUE(files.paths().empty()) << "no path";
  controller.OpenFileLocation(L"C:\\mock\\a.dll");
  EXPECT_TRUE(files.location().raises_busy());
  EXPECT_EQ(controller.state().busy_count, 1U);
  EXPECT_FALSE(enabled());
  controller.OpenFileLocation(L"C:\\mock\\b.dll");
  EXPECT_EQ(files.paths(), std::vector<std::wstring>{L"C:\\mock\\a.dll"}) << "one at a time";
  ASSERT_TRUE(files.location().Complete(dispatcher(), {}));
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(controller.state().busy_count, 0U);
  EXPECT_TRUE(enabled());
  EXPECT_FALSE(controller.state().notice);

  controller.OpenFileLocation(L"C:\\mock\\gone.dll");
  ASSERT_TRUE(files.location().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(controller.state().notice.value_or(Notice{}).kind, NoticeKind::kFileLocationFailed);
  EXPECT_TRUE(controller.state().notice.value_or(Notice{}).warning);
  EXPECT_EQ(controller.state().busy_count, 0U);

  controller.OpenFileLocation(L"C:\\mock\\late.dll");
  controller.Stop();
  EXPECT_EQ(files.location().cancels(), 1);
  EXPECT_FALSE(enabled());
  const std::size_t published = view.states().size();
  ASSERT_TRUE(files.location().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(view.states().size(), published);
}

TEST_F(ShellControllersTest, TheMarkerFollowsWarningsAndShowLogResetsIt) {
  FakeLogService service(check(), dispatcher());
  FakeLogView view(check());
  FakeNotices notices(check());
  LogController controller(service, view, notices);
  controller.Start();
  EXPECT_FALSE(controller.state().new_warnings);
  service.Warn(2);
  static_cast<void>(dispatcher().Drain());
  EXPECT_TRUE(controller.state().new_warnings);

  controller.ShowLog();
  EXPECT_EQ(view.opens(), 1);
  EXPECT_EQ(service.resets(), 1);
  EXPECT_FALSE(controller.state().new_warnings);
  EXPECT_TRUE(controller.state().window_open);
  EXPECT_TRUE(service.lines().raises_busy());
  EXPECT_EQ(controller.state().busy_count, 1U);
  EXPECT_FALSE(controller.state().enablement.enabled(LogCommand::kCopyLog));

  const auto lines =
      std::make_shared<const std::vector<std::wstring>>(std::vector<std::wstring>{L"mock line"});
  ASSERT_TRUE(service.lines().Complete(dispatcher(), lines));
  static_cast<void>(dispatcher().Drain());
  ASSERT_EQ(view.lines().size(), 1U);
  EXPECT_EQ(view.lines().front(), lines);
  EXPECT_EQ(controller.state().busy_count, 0U);
  EXPECT_TRUE(controller.state().enablement.enabled(LogCommand::kCopyLog));

  // A second Show Log brings the window up again and rereads.
  controller.ShowLog();
  EXPECT_EQ(view.opens(), 2);
  EXPECT_EQ(service.lines().calls(), 2);
}

TEST_F(ShellControllersTest, ClosingShowLogDropsALateRead) {
  FakeLogService service(check(), dispatcher());
  FakeLogView view(check());
  FakeNotices notices(check());
  LogController controller(service, view, notices);
  controller.Start();
  controller.ShowLog();
  controller.LogWindowClosed();
  EXPECT_EQ(service.lines().cancels(), 1);
  ASSERT_TRUE(
      service.lines().Complete(dispatcher(), std::make_shared<const std::vector<std::wstring>>()));
  static_cast<void>(dispatcher().Drain());
  EXPECT_TRUE(view.lines().empty());
  EXPECT_FALSE(controller.state().window_open);
  EXPECT_EQ(controller.state().busy_count, 0U);
}

TEST_F(ShellControllersTest, DebugLogFileTogglesAndAFailureIsANotice) {
  FakeLogService service(check(), dispatcher());
  service.set_log_file(L"C:\\mock\\logs\\qinternals.log");
  FakeLogView view(check());
  FakeNotices notices(check());
  LogController controller(service, view, notices);
  controller.Start();
  EXPECT_TRUE(controller.state().log_file);

  controller.ToggleDebugLogFile();
  EXPECT_FALSE(service.attach());
  EXPECT_FALSE(controller.state().enablement.enabled(LogCommand::kDebugLogFile));
  controller.ToggleDebugLogFile();
  EXPECT_EQ(service.log_file_switch().calls(), 1) << "one switch at a time";
  ASSERT_TRUE(service.log_file_switch().Complete(dispatcher(), std::optional<std::wstring>()));
  static_cast<void>(dispatcher().Drain());
  EXPECT_FALSE(controller.state().log_file);
  EXPECT_TRUE(controller.state().enablement.enabled(LogCommand::kDebugLogFile));

  controller.ToggleDebugLogFile();
  EXPECT_TRUE(service.attach());
  ASSERT_TRUE(service.log_file_switch().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  EXPECT_FALSE(controller.state().log_file);
  ASSERT_EQ(notices.notices().size(), 1U);
  EXPECT_EQ(notices.notices().front().kind, NoticeKind::kLogFileFailed);
  EXPECT_TRUE(notices.notices().front().warning);
  EXPECT_EQ(controller.state().busy_count, 0U);
}

TEST_F(ShellControllersTest, FolderAndDiagnosticsReportByNoticeAndACancelIsSilent) {
  FakeLogService service(check(), dispatcher());
  FakeLogView view(check());
  FakeNotices notices(check());
  LogController controller(service, view, notices);
  controller.Start();
  controller.SaveDiagnostics();
  controller.OpenLogFolder();
  EXPECT_EQ(controller.state().busy_count, 2U);
  ASSERT_TRUE(service.save().Complete(dispatcher(), std::wstring(L"C:\\mock\\d.zip")));
  ASSERT_TRUE(service.folder().Complete(dispatcher(), std::unexpected(Canceled())));
  static_cast<void>(dispatcher().Drain());
  ASSERT_EQ(notices.notices().size(), 1U);
  EXPECT_EQ(notices.notices().front().kind, NoticeKind::kDiagnosticsSaved);
  EXPECT_EQ(notices.notices().front().detail, L"C:\\mock\\d.zip");
  EXPECT_FALSE(notices.notices().front().warning);

  controller.OpenLogFolder();
  ASSERT_TRUE(service.folder().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  ASSERT_EQ(notices.notices().size(), 2U);
  EXPECT_EQ(notices.notices().back().kind, NoticeKind::kLogFolderFailed);
  EXPECT_EQ(controller.state().busy_count, 0U);
}

TEST_F(ShellControllersTest, LogStopDisablesEverythingAndIgnoresResults) {
  FakeLogService service(check(), dispatcher());
  FakeLogView view(check());
  FakeNotices notices(check());
  LogController controller(service, view, notices);
  controller.Start();
  controller.SaveDiagnostics();
  ASSERT_TRUE(service.save().Complete(dispatcher(), std::wstring(L"late")));
  controller.Stop();
  controller.Stop();
  EXPECT_EQ(service.stops(), 1);
  static_cast<void>(dispatcher().Drain());
  controller.ShowLog();
  EXPECT_EQ(view.opens(), 0);
  EXPECT_TRUE(notices.notices().empty());
  EXPECT_EQ((EnabledOf<LogState, LogCommand, kLogCommandCount>(controller.state())),
            std::vector<bool>(kLogCommandCount, false));
}

TEST_F(ShellControllersTest, AboutOpensAtOnceAndFillsWhenTheFactsArrive) {
  FakeAboutService service(check());
  FakeAboutView view(check());
  FakeNotices notices(check());
  AboutController controller(service, view, notices);
  controller.Start();
  controller.Open();
  EXPECT_EQ(view.opens(), 1);
  EXPECT_TRUE(controller.state().open);
  EXPECT_EQ(controller.state().busy_count, 1U);
  EXPECT_FALSE(controller.state().enablement.enabled(AboutCommand::kAbout)) << "one About";
  EXPECT_FALSE(controller.state().enablement.enabled(AboutCommand::kCopyDetails));

  const auto facts = std::make_shared<const std::vector<std::wstring>>(
      std::vector<std::wstring>{L"QInternals 0.1.0"});
  ASSERT_TRUE(service.facts().Complete(dispatcher(), facts));
  static_cast<void>(dispatcher().Drain());
  ASSERT_EQ(view.facts().size(), 1U);
  EXPECT_EQ(view.facts().front(), facts);
  EXPECT_TRUE(controller.state().enablement.enabled(AboutCommand::kCopyDetails));
  EXPECT_EQ(controller.state().busy_count, 0U);

  controller.Closed();
  EXPECT_TRUE(controller.state().enablement.enabled(AboutCommand::kAbout));
}

TEST_F(ShellControllersTest, AboutClosedEarlyDropsTheReadAndFailuresAreNotices) {
  FakeAboutService service(check());
  FakeAboutView view(check());
  FakeNotices notices(check());
  AboutController controller(service, view, notices);
  controller.Start();
  controller.Open();
  ASSERT_TRUE(service.facts().Complete(dispatcher(), std::unexpected(Denied())));
  controller.Closed();
  static_cast<void>(dispatcher().Drain());
  EXPECT_TRUE(notices.notices().empty()) << "a read for a closed About is dropped";
  EXPECT_EQ(controller.state().busy_count, 0U);

  controller.Open();
  ASSERT_TRUE(service.facts().Complete(dispatcher(), std::unexpected(Denied())));
  controller.OpenLink();
  ASSERT_TRUE(service.link().Complete(dispatcher(), std::unexpected(Denied())));
  static_cast<void>(dispatcher().Drain());
  ASSERT_EQ(notices.notices().size(), 2U);
  EXPECT_EQ(notices.notices().at(0).kind, NoticeKind::kAboutFailed);
  EXPECT_EQ(notices.notices().at(1).kind, NoticeKind::kProjectPageFailed);
  EXPECT_TRUE(view.facts().empty());

  controller.Stop();
  controller.Closed();
  controller.Open();
  EXPECT_EQ(view.opens(), 2);
  EXPECT_EQ((EnabledOf<AboutState, AboutCommand, kAboutCommandCount>(controller.state())),
            std::vector<bool>(kAboutCommandCount, false));
}

}  // namespace
}  // namespace qi::controllers
