// ModulesController's file checks: the Verify and Not verified only boxes, the revocation option
// before and during a search, its progress, what an Auto-refresh asks, and Verify Signature.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "files_fakes.h"
#include "modules_fakes.h"
#include "qi/controllers/modules_controller.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/native/values.h"
#include "qi/services/module_service.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

using native::RevocationMode;
using services::ModuleCheck;

constexpr ProcessKey kMock{.pid = 100, .create_time = 1};
constexpr ProcessKey kEarlier{.pid = 50, .create_time = 1};
constexpr snapshot::FileRowKey kRow{.process = kMock, .base = 1};

class StateView final : public ModulesView {
 public:
  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& /*rows*/,
                const std::vector<std::uint32_t>& /*order*/) override {}
  void ShowOrder(const std::vector<std::uint32_t>& /*order*/) override {}
  void ShowState(const ModulesState& /*state*/) override {}
};

// A module of `nt_path` in `process`, at kRow's base.
[[nodiscard]] services::FoundModule ModuleOf(const ProcessKey& process,
                                             const std::wstring& nt_path) {
  services::FoundModule row;
  row.row.process = process;
  row.row.base = kRow.base;
  row.row.nt_path = nt_path;
  row.path = nt_path;
  return row;
}

// A result of `rows`.
[[nodiscard]] services::ModuleSearchResult ResultOf(std::vector<services::FoundModule> rows) {
  const std::size_t count = rows.size();
  return {.rows = std::make_shared<const std::vector<services::FoundModule>>(std::move(rows)),
          .modules = count,
          .processes = 1,
          .failures = {},
          .taken = {}};
}

// One module of kMock, of `nt_path`.
[[nodiscard]] services::ModuleSearchResult OneModule(const std::wstring& nt_path) {
  return ResultOf({ModuleOf(kMock, nt_path)});
}

class ModulesChecksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    controller_.Start();
    signatures_.Start(
        [this](const services::SignatureOptions& options) { controller_.SetSignatures(options); });
  }
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] test_support::ManualDispatcher& dispatcher() noexcept { return dispatcher_; }
  [[nodiscard]] FakeModuleService& service() noexcept { return service_; }
  [[nodiscard]] FakeFileFactsService& files() noexcept { return files_; }
  [[nodiscard]] SignaturesController& signatures() noexcept { return signatures_; }
  [[nodiscard]] ModulesController& controller() noexcept { return controller_; }
  [[nodiscard]] const ModulesState& state() const noexcept { return controller_.state(); }
  // The check of the latest search, and its mode; cache only without one.
  [[nodiscard]] std::optional<ModuleCheck> last_check() const {
    return service_.queries().back().check;
  }
  [[nodiscard]] RevocationMode last_mode() const {
    return last_check().value_or(ModuleCheck{.revocation = RevocationMode::kCacheOnly}).revocation;
  }
  void Complete(Result<services::ModuleSearchResult> result) {
    service_.Complete(std::move(result));
    static_cast<void>(dispatcher_.Drain());
  }
  // A search of `result`, then the signature of its row `row` checked by hand.
  void ShowAndVerify(const services::ModuleSearchResult& result, std::size_t row = 0) {
    controller_.Search();
    Complete(result);
    controller_.VerifySignature(result.rows->at(row));
    EXPECT_TRUE(files_.verify().Complete(dispatcher_, SignedFacts(L"Mock Signer")));
    static_cast<void>(dispatcher_.Drain());
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeModuleService service_{check_, dispatcher_};
  FakeFileFactsService files_{check_, dispatcher_};
  FakeSettingsService settings_{check_, services::ThemeChoice::kLight};
  FakeNotices notices_{check_};
  FakeSignaturesView signatures_view_{check_};
  SignaturesController signatures_{files_, settings_, notices_, signatures_view_,
                                   MockVerdictWords()};
  StateView view_;
  ModulesController controller_{service_, view_, {}, &signatures_};
};

// Verify Signatures of the Options menu does not check a search: its own box does.
TEST_F(ModulesChecksTest, TheBoxesDecideWhatASearchChecks) {
  signatures().ToggleVerify();
  controller().Search();
  EXPECT_EQ(last_check(), std::nullopt);
  EXPECT_FALSE(state().enablement.enabled(ModuleCommand::kUnverifiedOnly));
  controller().SetUnverifiedOnly(true);
  EXPECT_FALSE(state().unverified_only) << "only with Verify";
  controller().SetVerify(true);
  EXPECT_TRUE(state().verify);
  controller().SetUnverifiedOnly(true);
  controller().Search();
  EXPECT_EQ(
      last_check(),
      (ModuleCheck{.revocation = RevocationMode::kOnline, .unverified_only = true, .asked = true}));
  EXPECT_TRUE(service().busy(1));
  controller().SetVerify(false);
  EXPECT_FALSE(state().enablement.enabled(ModuleCommand::kUnverifiedOnly));
  controller().SetVerify(true);
  EXPECT_TRUE(state().unverified_only) << "the box keeps its choice";
}

// Cache only from the next search on; a search that asks the servers starts again without them.
TEST_F(ModulesChecksTest, TurningTheServersOffDuringASearchStartsItAgain) {
  controller().SetVerify(true);
  controller().Search();
  EXPECT_EQ(last_mode(), RevocationMode::kOnline);
  signatures().ToggleOnline();
  ASSERT_EQ(service().queries().size(), 2U);
  ASSERT_TRUE(last_check());
  EXPECT_EQ(last_mode(), RevocationMode::kCacheOnly);
  EXPECT_TRUE(service().busy(1));
  EXPECT_EQ(service().cancels(), 1);
  signatures().ToggleOnline();
  EXPECT_EQ(service().queries().size(), 2U) << "the other way the search goes on";
}

TEST_F(ModulesChecksTest, TheProgressIsThatOfTheSearchInFlight) {
  controller().SetVerify(true);
  controller().Search();
  constexpr services::ModuleCheckProgress kSome{.checked = 2, .files = 4};
  service().Progress(kSome);
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(state().checks, kSome);
  controller().Search();
  EXPECT_EQ(state().checks, services::ModuleCheckProgress{});
  service().Progress(kSome, 0);
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(state().checks, services::ModuleCheckProgress{}) << "of the search before";
}

// It starts by itself: no server is asked, and no file on a share opened. Refresh, which the user
// presses, asks them again.
TEST_F(ModulesChecksTest, AnAutoRefreshAsksNoServer) {
  controller().SetVerify(true);
  controller().Search();
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  controller().SetAutoRefresh(kAutoRefreshIntervals.at(1));
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U) << "shown again";
  EXPECT_EQ(last_check(), (ModuleCheck{.revocation = RevocationMode::kCacheOnly, .asked = false}));
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  controller().Refresh();
  EXPECT_EQ(last_check(), (ModuleCheck{.revocation = RevocationMode::kOnline, .asked = true}));
}

// The result of Verify Signature stays with its row while the same file is mapped there.
TEST_F(ModulesChecksTest, AVerdictByHandStaysWithItsFile) {
  ShowAndVerify(OneModule(L"\\Device\\mock\\a.dll"));
  ASSERT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  controller().Refresh();
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  EXPECT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  controller().Refresh();
  Complete(OneModule(L"\\Device\\mock\\b.dll"));
  EXPECT_EQ(snapshot::FindFacts(state().checked.get(), kRow), nullptr) << "another file";
  ShowAndVerify(OneModule(L"\\Device\\mock\\a.dll"));
  controller().SetVerify(true);
  controller().Search();
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  EXPECT_TRUE(state().checked->empty()) << "the search checked every row";
}

// A refresh that moves the row to another index keeps its verdict: the lookup reads the new
// result's index, not the one before.
TEST_F(ModulesChecksTest, AVerdictByHandFollowsItsRowToAnotherIndex) {
  ShowAndVerify(OneModule(L"\\Device\\mock\\a.dll"));
  ASSERT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  controller().Refresh();
  Complete(ResultOf(
      {ModuleOf(kEarlier, L"\\Device\\mock\\b.dll"), ModuleOf(kMock, L"\\Device\\mock\\a.dll")}));
  EXPECT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
}

// A result shorter than the one before keeps the verdict of a row still in it.
TEST_F(ModulesChecksTest, AShorterResultKeepsAVerdictStillInIt) {
  ShowAndVerify(ResultOf({ModuleOf(kEarlier, L"\\Device\\mock\\b.dll"),
                          ModuleOf(kMock, L"\\Device\\mock\\a.dll")}),
                1);
  ASSERT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  controller().Refresh();
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  EXPECT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
}

// Two rows at one process and base: the verdict stays while the first maps its file.
TEST_F(ModulesChecksTest, TwoRowsAtABaseKeepTheVerdictOfTheFirst) {
  const services::FoundModule first = ModuleOf(kMock, L"\\Device\\mock\\a.dll");
  const services::FoundModule second = ModuleOf(kMock, L"\\Device\\mock\\b.dll");
  ShowAndVerify(ResultOf({first}));
  controller().Refresh();
  Complete(ResultOf({first, second}));
  EXPECT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  controller().Refresh();
  Complete(ResultOf({second, first}));
  EXPECT_EQ(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
}

// A check that ends after a search put another file at its base gives no verdict to that row.
TEST_F(ModulesChecksTest, ACheckThatEndsAfterAnotherFileCameLeavesItAlone) {
  controller().Search();
  const services::ModuleSearchResult first = OneModule(L"\\Device\\mock\\a.dll");
  Complete(first);
  controller().VerifySignature(first.rows->front());
  controller().Refresh();
  Complete(OneModule(L"\\Device\\mock\\b.dll"));
  EXPECT_TRUE(files().verify().Complete(dispatcher(), SignedFacts(L"Mock Signer")));
  static_cast<void>(dispatcher().Drain());
  EXPECT_EQ(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
}

// An Auto-refresh with Verify opens no share and asks no server: the verdict by hand stays. A file
// replaced at the same path loses it.
TEST_F(ModulesChecksTest, AnAutoRefreshKeepsTheVerdictByHand) {
  constexpr std::uint64_t kFirst = 1;
  controller().SetVisible(true);
  controller().SetVerify(true);
  controller().Search();
  const services::ModuleSearchResult first = OneModule(L"\\Device\\mock\\a.dll");
  Complete(first);
  controller().VerifySignature(first.rows->front());
  EXPECT_TRUE(
      files().verify().Complete(dispatcher(), FromFile(SignedFacts(L"Mock Signer"), kFirst)));
  static_cast<void>(dispatcher().Drain());
  controller().SetAutoRefresh(kAutoRefreshIntervals.at(1));
  service().Fire();
  static_cast<void>(dispatcher().Drain());
  ASSERT_TRUE(last_check());
  EXPECT_FALSE(last_check().value_or(ModuleCheck{}).asked);
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  ASSERT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr);
  ASSERT_EQ(files().open().size(), 1U) << "the file's identity";
  files().Answer({{L"\\Device\\mock\\a.dll", FromFile(SignedFacts(L"Mock Signer"), kFirst)}});
  EXPECT_NE(snapshot::FindFacts(state().checked.get(), kRow), nullptr) << "the same file";
  service().Fire();
  static_cast<void>(dispatcher().Drain());
  Complete(OneModule(L"\\Device\\mock\\a.dll"));
  files().Answer({{L"\\Device\\mock\\a.dll", FromFile(SignedFacts(L"Mock Signer"), kFirst + 1)}});
  EXPECT_EQ(snapshot::FindFacts(state().checked.get(), kRow), nullptr) << "replaced";
}

// qi modules has no options to follow: its query's check is its own.
TEST(ModulesChecksOptionsTest, WithoutOptionsTheQuerysCheckStands) {
  ThreadCheck check;
  test_support::ManualDispatcher dispatcher;
  FakeModuleService service(check, dispatcher);
  StateView view;
  services::ModuleQuery query;
  query.check = ModuleCheck{.revocation = RevocationMode::kCacheOnly, .unverified_only = true};
  ModulesController controller(service, view, query);
  controller.Start();
  controller.Search();
  EXPECT_EQ(service.queries().back().check, query.check);
}

}  // namespace
}  // namespace qi::controllers
