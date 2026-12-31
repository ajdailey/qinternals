// SignaturesController: the options saved and followed, the notice of the servers, one check at a
// time with its notice, Cancel and Stop. And the task list over the controllers' states.

#include "qi/controllers/signatures_controller.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "files_fakes.h"
#include "qi/common/error.h"
#include "qi/controllers/handles_controller.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/notice.h"
#include "qi/controllers/process_modules_controller.h"
#include "qi/controllers/processes_controller.h"
#include "qi/controllers/tasks.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/operation.h"
#include "qi/services/settings_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using services::SignatureOptions;

class SignaturesControllerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] const services::CheckedFile& file() const noexcept { return file_; }
  [[nodiscard]] FakeFileFactsService& files() noexcept { return files_; }
  [[nodiscard]] FakeSettingsService& settings() noexcept { return settings_; }
  [[nodiscard]] FakeNotices& notices() noexcept { return notices_; }
  [[nodiscard]] SignaturesController& controller() noexcept { return controller_; }
  void Start() {
    controller_.Start([this](const SignatureOptions& options) { followed_.push_back(options); });
  }
  [[nodiscard]] const std::vector<SignatureOptions>& followed() const noexcept { return followed_; }
  // Completes the check in flight and drains.
  void Complete(Result<services::FileFactsPointer> result) {
    EXPECT_TRUE(files_.verify().Complete(dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_.Drain());
  }

 private:
  services::CheckedFile file_{.path = L"C:\\mock\\a.exe"};
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeFileFactsService files_{check_, dispatcher_};
  FakeSettingsService settings_{check_, services::ThemeChoice::kLight};
  FakeNotices notices_{check_};
  FakeSignaturesView view_{check_};
  SignaturesController controller_{files_, settings_, notices_, view_, MockVerdictWords()};
  std::vector<SignatureOptions> followed_;
};

// Off and online at first. Turning the option on says once that servers are asked, and not when
// they are not.
TEST_F(SignaturesControllerTest, TheOptionsAreSavedAndFollowed) {
  Start();
  EXPECT_EQ(controller().state().options, SignatureOptions{});
  EXPECT_FALSE(SignatureOptions{}.verify);
  EXPECT_TRUE(SignatureOptions{}.online);
  controller().ToggleVerify();
  EXPECT_EQ(settings().signature_options(), (SignatureOptions{.verify = true, .online = true}));
  ASSERT_EQ(notices().notices().size(), 1U);
  EXPECT_EQ(notices().notices().front().kind, NoticeKind::kSignaturesOnline);
  controller().ToggleOnline();
  controller().ToggleVerify();
  controller().ToggleVerify();
  EXPECT_EQ(notices().notices().size(), 1U) << "no server is asked";
  EXPECT_EQ(followed(), (std::vector<SignatureOptions>{{.verify = false, .online = true},
                                                       {.verify = true, .online = true},
                                                       {.verify = true, .online = false},
                                                       {.verify = false, .online = false},
                                                       {.verify = true, .online = false}}));
}

TEST_F(SignaturesControllerTest, AFailedSaveChangesNothing) {
  Start();
  settings().FailNextSave();
  EXPECT_THROW(controller().ToggleVerify(), std::bad_alloc);
  EXPECT_FALSE(controller().state().options.verify);
  controller().ToggleVerify();
  EXPECT_TRUE(controller().state().options.verify);
}

// One check at a time, busy, under the option of the moment: the notice names the file, the signer
// and the verdict.
TEST_F(SignaturesControllerTest, ACheckIsBusyAndItsResultANotice) {
  Start();
  controller().ToggleOnline();
  services::FileFactsPointer found;
  ASSERT_TRUE(controller().Verify(
      file(), L"a.exe", [&found](const services::FileFactsPointer& facts) { found = facts; }));
  EXPECT_EQ(files().verified().front().first, file());
  EXPECT_EQ(files().verified().front().second, native::RevocationMode::kCacheOnly);
  EXPECT_TRUE(files().verify().raises_busy());
  EXPECT_TRUE(controller().state().checking);
  EXPECT_EQ(controller().state().busy_count, 1U);
  EXPECT_FALSE(controller().state().enablement.enabled(SignatureCommand::kVerifySignature));
  EXPECT_FALSE(controller().Verify(file(), L"a.exe", [](const services::FileFactsPointer&) {}));
  Complete(SignedFacts(L"Mock Signer"));
  EXPECT_NE(found, nullptr);
  EXPECT_EQ(controller().state().busy_count, 0U);
  EXPECT_FALSE(controller().state().checking);
  EXPECT_EQ(notices().notices().back(),
            (Notice{.kind = NoticeKind::kSignature, .detail = L"a.exe: verified: Mock Signer"}));

  enrich::FileFacts unsigned_file;
  unsigned_file.signature = enrich::Signature{.verdict = enrich::Verdict::kUnsigned};
  static_cast<void>(
      controller().Verify(file(), L"b.exe", [](const services::FileFactsPointer&) {}));
  Complete(std::make_shared<const enrich::FileFacts>(unsigned_file));
  EXPECT_EQ(
      notices().notices().back(),
      (Notice{.kind = NoticeKind::kSignature, .detail = L"b.exe: mock verdict", .warning = true}));
  // Trusted signature, but not every mapping of the image compared.
  enrich::FileFacts partly;
  partly.signature = enrich::Signature{.verdict = enrich::Verdict::kPartlyCompared};
  static_cast<void>(
      controller().Verify(file(), L"c.exe", [](const services::FileFactsPointer&) {}));
  Complete(std::make_shared<const enrich::FileFacts>(partly));
  EXPECT_TRUE(notices().notices().back().warning);
  EXPECT_FALSE(controller().Verify({}, L"none", [](const services::FileFactsPointer&) {}));
}

// A canceled check gives no notice, a failed one its error; both give no facts.
TEST_F(SignaturesControllerTest, CancelAndFailureEndTheCheck) {
  Start();
  int ended = 0;
  const auto count = [&ended](const services::FileFactsPointer& facts) {
    ended += facts == nullptr ? 1 : 0;
  };
  static_cast<void>(controller().Verify(file(), L"a.exe", count));
  controller().Cancel();
  EXPECT_EQ(files().verify().cancels(), 1);
  Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock cancel")));
  EXPECT_TRUE(notices().notices().empty());
  static_cast<void>(controller().Verify(file(), L"a.exe", count));
  Complete(std::unexpected(Error::Win32(1, L"mock thread")));
  ASSERT_EQ(notices().notices().size(), 1U);
  EXPECT_EQ(notices().notices().front().kind, NoticeKind::kSignatureFailed);
  EXPECT_EQ(ended, 2);
}

TEST_F(SignaturesControllerTest, StopCancelsTheCheckAndDisablesEveryCommand) {
  Start();
  bool ended = false;
  static_cast<void>(controller().Verify(
      file(), L"a.exe", [&ended](const services::FileFactsPointer&) { ended = true; }));
  controller().Stop();
  EXPECT_EQ(files().verify().cancels(), 1);
  Complete(SignedFacts(L"Mock Signer"));
  EXPECT_FALSE(ended);
  EXPECT_TRUE(notices().notices().empty());
  for (std::size_t i = 0; i < kSignatureCommandCount; ++i) {
    EXPECT_FALSE(controller().state().enablement.enabled(static_cast<SignatureCommand>(i))) << i;
  }
}

// Each kind from the state that shows it, in the list's order.
TEST(RunningTasksTest, EachTaskComesFromItsControllersState) {
  HandlesState handles;
  ModulesState modules;
  SignaturesState signatures;
  ProcessesState processes;
  ProcessModulesState process_modules;
  const auto tasks = [&] {
    return RunningTasks(handles, modules, signatures, processes, process_modules);
  };
  EXPECT_TRUE(tasks().empty());
  handles.search = SearchState::kSearching;
  handles.done = 1;
  handles.total = 4;
  constexpr std::uint64_t kHandleSearch = 7;
  constexpr std::uint64_t kModuleSearch = 8;
  constexpr std::uint64_t kCheck = 9;
  handles.search_number = kHandleSearch;
  modules.search = SearchState::kSearching;
  modules.checks = {.checked = 2, .files = 4};
  modules.search_number = kModuleSearch;
  signatures.checking = true;
  signatures.check_number = kCheck;
  processes.files_left = 3;
  process_modules.files_left = 4;
  EXPECT_EQ(tasks(),
            (std::vector<RunningTask>{
                {.kind = TaskKind::kHandleSearch, .done = 1, .total = 4, .number = kHandleSearch},
                {.kind = TaskKind::kModuleSearch, .done = 2, .total = 4, .number = kModuleSearch},
                {.kind = TaskKind::kVerifySignature, .number = kCheck},
                {.kind = TaskKind::kProcessFiles, .left = 3},
                {.kind = TaskKind::kModuleFiles, .left = 4, .signatures = true}}));
}

// Check Revocation Online turned off during a check: it starts again without the servers, with the
// same result callback, and the old one's answer is dropped.
TEST_F(SignaturesControllerTest, TurningTheServersOffStartsACheckAgain) {
  Start();
  int called = 0;
  ASSERT_TRUE(controller().Verify(file(), L"a.exe",
                                  [&called](const services::FileFactsPointer&) { ++called; }));
  const std::uint64_t number = controller().state().check_number;
  controller().ToggleOnline();
  ASSERT_EQ(files().verified().size(), 2U);
  EXPECT_EQ(files().verified().back(), std::pair(file(), native::RevocationMode::kCacheOnly));
  EXPECT_EQ(controller().state().check_number, number) << "the same task";
  Complete(SignedFacts(L"Mock Signer"));
  EXPECT_EQ(called, 1);
  EXPECT_FALSE(controller().state().checking);
  EXPECT_EQ(controller().state().busy_count, 0U);
  controller().ToggleOnline();
  EXPECT_EQ(files().verified().size(), 2U) << "turned on: nothing starts";

  ASSERT_TRUE(controller().Verify(file(), L"a.exe", [](const services::FileFactsPointer&) {}));
  controller().Cancel();
  controller().ToggleOnline();
  EXPECT_EQ(files().verified().size(), 3U) << "a canceled check is not started again";
}

}  // namespace
}  // namespace qi::controllers
