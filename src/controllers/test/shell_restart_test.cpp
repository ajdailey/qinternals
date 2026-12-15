// ShellController's elevated restart: the settings written before the launch, the window closed
// only once the new instance shows, every failure a notice; the banner.

#include <gtest/gtest.h>

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "fakes.h"
#include "qi/common/error.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/shell_controller.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;

class ShellControllerTest : public ::testing::Test {
 protected:
  void SetUp() override { controller_.Start(); }
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] Pending<void>& flush() noexcept { return settings_.flush(); }
  [[nodiscard]] Pending<void>& launch() noexcept { return restart_.restart(); }
  [[nodiscard]] ShellController& controller() noexcept { return controller_; }
  [[nodiscard]] int closes() const noexcept { return view_.closes(); }
  [[nodiscard]] bool enabled() {
    return controller_.state().enablement.enabled(ShellCommand::kRestartAsAdministrator);
  }
  // The notice shown; its defaults, with serial 0, for none.
  [[nodiscard]] Notice notice() { return controller_.state().notice.value_or(Notice{}); }
  // Completes `pending` and runs its completion.
  void Finish(Pending<void>& pending, const Result<void>& result) {
    EXPECT_TRUE(pending.Complete(dispatcher_, result));
    static_cast<void>(dispatcher_.Drain());
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeSettingsService settings_{check_, services::ThemeChoice::kLight};
  FakeRestartService restart_{check_};
  FakeShellView view_{check_};
  FakeFileService files_{check_};
  ShellController controller_{
      settings_, restart_, files_, view_, {.dark_available = true, .elevated = false}};
};

TEST_F(ShellControllerTest, RestartFlushesSettingsBeforeLaunching) {
  EXPECT_TRUE(enabled());
  controller().RestartAsAdministrator();
  EXPECT_TRUE(flush().raises_busy());
  EXPECT_EQ(launch().calls(), 0) << "nothing starts before the settings are written";
  EXPECT_FALSE(enabled());
  controller().RestartAsAdministrator();
  EXPECT_EQ(flush().calls(), 1) << "one restart at a time";
  Finish(flush(), {});
  EXPECT_TRUE(launch().raises_busy());
  EXPECT_EQ(controller().state().busy_count, 1U);
  EXPECT_FALSE(enabled());

  Finish(launch(), std::unexpected(Error::Win32(kErrorAccessDenied, L"mock launch")));
  EXPECT_EQ(controller().state().busy_count, 0U);
  controller().RestartAsAdministrator();
  Finish(flush(), std::unexpected(Error::Win32(kErrorAccessDenied, L"mock save")));
  EXPECT_EQ(launch().calls(), 1) << "a failed write starts nothing";
  EXPECT_EQ(notice().kind, NoticeKind::kRestartUnsaved);
  EXPECT_TRUE(notice().warning);
  EXPECT_TRUE(enabled()) << "to try again";
  EXPECT_EQ(closes(), 0);
}

TEST_F(ShellControllerTest, TheWindowClosesOnlyAfterTheElevatedInstanceStarts) {
  const auto restart = [this](const Result<void>& result) {
    controller().RestartAsAdministrator();
    Finish(flush(), {});
    EXPECT_EQ(closes(), 0) << "not before the instance shows";
    Finish(launch(), result);
  };
  restart(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock prompt")));
  EXPECT_EQ(closes(), 0);
  EXPECT_EQ(notice().kind, NoticeKind::kRestartDeclined);
  EXPECT_FALSE(notice().warning);
  restart(std::unexpected(Error::Win32(kErrorAccessDenied, L"mock launch")));
  EXPECT_EQ(closes(), 0);
  EXPECT_EQ(notice().kind, NoticeKind::kRestartFailed);
  EXPECT_TRUE(notice().warning);
  EXPECT_TRUE(enabled());
  restart({});
  EXPECT_EQ(closes(), 1);
  EXPECT_FALSE(enabled()) << "the window is closing";
}

TEST_F(ShellControllerTest, StopCancelsARestart) {
  controller().RestartAsAdministrator();
  Finish(flush(), {});
  controller().Stop();
  EXPECT_EQ(launch().cancels(), 1);
  Finish(launch(), {});
  EXPECT_EQ(closes(), 0) << "a result after Stop closes nothing";
}

TEST_F(ShellControllerTest, RestartAndTheBannerFollowElevation) {
  EXPECT_TRUE(controller().state().banner);
  controller().HideBanner();
  EXPECT_FALSE(controller().state().banner);
  EXPECT_TRUE(enabled()) << "still under File";

  ThreadCheck check;
  FakeSettingsService settings(check, services::ThemeChoice::kLight);
  FakeRestartService restart(check);
  FakeShellView view(check);
  FakeFileService files(check);
  ShellController elevated(settings, restart, files, view,
                           {.dark_available = true, .elevated = true});
  elevated.Start();
  EXPECT_FALSE(elevated.state().banner);
  EXPECT_FALSE(elevated.state().enablement.enabled(ShellCommand::kRestartAsAdministrator));
  elevated.RestartAsAdministrator();
  EXPECT_EQ(settings.flush().calls(), 0);
}

}  // namespace
}  // namespace qi::controllers
