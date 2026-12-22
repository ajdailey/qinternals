// ProcessModulesController on a ManualDispatcher with the fake module service: a query per
// selection while visible, none while hidden, another virtual size queried after the rest, another
// process canceling the query in flight, a PID reuse left out, a canceled and a failed
// query, the update interval as the views' reuse period, and Stop.

#include "qi/controllers/process_modules_controller.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fakes.h"
#include "files_fakes.h"
#include "modules_fakes.h"
#include "qi/common/error.h"
#include "qi/common/process_key.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"

namespace qi::controllers {
namespace {

constexpr ProcessKey kMock{.pid = 120, .create_time = 7};
constexpr ProcessKey kReused{.pid = 120, .create_time = 9};
constexpr ProcessKey kOther{.pid = 240, .create_time = 8};
constexpr std::uint64_t kSnapshot = 10;
constexpr std::uint64_t kSize = 4096;
constexpr std::uint64_t kRests = 10;  // Snapshots past any rest.
constexpr std::uint32_t kErrorAccessDenied = 5;

class FakeProcessModulesView final : public ProcessModulesView {
 public:
  explicit FakeProcessModulesView(ThreadCheck& check) : check_(&check) {}

  void ShowRows(const std::shared_ptr<const std::vector<services::FoundModule>>& rows) override {
    check_->Check("ShowRows");
    rows_ = rows;
  }
  void ShowState(const ProcessModulesState& state) override {
    check_->Check("ShowState");
    state_ = state;
  }

  [[nodiscard]] std::size_t row_count() const { return rows_ ? rows_->size() : 0; }
  [[nodiscard]] const ProcessModulesState& state() const noexcept { return state_; }

 private:
  ThreadCheck* check_;
  std::shared_ptr<const std::vector<services::FoundModule>> rows_;
  ProcessModulesState state_;
};

// A result of one row, of `process`.
[[nodiscard]] services::ModuleSearchResult RowOf(const ProcessKey& process) {
  services::FoundModule row;
  row.row.process = process;
  row.path = L"C:\\mock\\a.dll";
  return services::ModuleSearchResult{
      .rows = std::make_shared<const std::vector<services::FoundModule>>(1, row),
      .modules = 1,
      .processes = 1,
      .failures = {},
      .taken = std::chrono::system_clock::time_point(std::chrono::seconds(1))};
}

class ProcessModulesControllerTest : public ::testing::Test {
 protected:
  void SetUp() override { controller_.Start(); }
  void TearDown() override {
    EXPECT_EQ(check_.TakeViolations(), std::vector<std::string>{}) << "calls off the test thread";
  }

  [[nodiscard]] FakeModuleService& service() noexcept { return service_; }
  [[nodiscard]] FakeProcessModulesView& view() noexcept { return view_; }
  [[nodiscard]] ProcessModulesController& controller() noexcept { return controller_; }
  [[nodiscard]] FakeFileFactsService& files() noexcept { return files_; }
  [[nodiscard]] FakeNotices& notices() noexcept { return notices_; }
  // Answers the lazy requests for `nt_path`.
  void Answer(const std::wstring& nt_path, const std::wstring& signer) {
    files_.Answer({{nt_path, SignedFacts(signer)}});
  }
  void CompleteVerify(Result<services::FileFactsPointer> result) {
    EXPECT_TRUE(files_.verify().Complete(dispatcher_, std::move(result)));
    static_cast<void>(dispatcher_.Drain());
  }
  // Completes search `index` (the latest by default) with `result`.
  void Complete(Result<services::ModuleSearchResult> result,
                std::optional<std::size_t> index = {}) {
    service_.Complete(std::move(result), index);
    static_cast<void>(dispatcher_.Drain());
  }

 private:
  ThreadCheck check_;
  test_support::ManualDispatcher dispatcher_;
  FakeModuleService service_{check_, dispatcher_};
  FakeProcessModulesView view_{check_};
  FakeFileFactsService files_{check_, dispatcher_};
  FakeSettingsService settings_{check_, services::ThemeChoice::kLight};
  FakeNotices notices_{check_};
  FakeSignaturesView signatures_view_{check_};
  SignaturesController signatures_{files_, settings_, notices_, signatures_view_,
                                   MockVerdictWords()};
  ProcessModulesController controller_{service_, files_, signatures_, view_};
};

TEST_F(ProcessModulesControllerTest, AQueryRunsForTheSelectionOnceVisible) {
  controller().Follow(kMock, kSnapshot, kSize);
  EXPECT_TRUE(service().queries().empty());
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 1U);
  EXPECT_EQ(service().queries().front(), (services::ModuleQuery{.pattern = {},
                                                                .regex = false,
                                                                .pid = kMock.pid,
                                                                .process = {},
                                                                .mapped_views = true,
                                                                .relocated_only = false,
                                                                .failed_processes = true}));
  EXPECT_FALSE(service().busy(0));
  EXPECT_EQ(controller().busy_count(), 0U);
  EXPECT_EQ(view().state().background_count, 1U);
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  Complete(RowOf(kMock));
  EXPECT_EQ(view().row_count(), 1U);
  EXPECT_EQ(view().state().search, SearchState::kDone);
  EXPECT_EQ(view().state().found, 1U);
  EXPECT_EQ(view().state().background_count, 0U);
  EXPECT_TRUE(view().state().enablement.enabled(ProcessModuleCommand::kCopyPath));
  controller().SetVisible(false);
  controller().SetVisible(true);
  EXPECT_EQ(service().queries().size(), 1U) << "the rows are of this process and size";
}

// An idle process keeps its virtual size and is not queried again; another size is queried once
// the rest after the last query has passed. Without a size every snapshot counts as a change.
TEST_F(ProcessModulesControllerTest, AnotherVirtualSizeQueriesAgainAfterTheRest) {
  constexpr std::uint64_t kIdle = kSnapshot + 5;
  constexpr std::uint64_t kGrown = kSnapshot + 6;
  constexpr std::uint64_t kDuring = kSnapshot + 7;
  constexpr std::uint64_t kInsideRest = kSnapshot + 9;
  constexpr std::uint64_t kAfterRest = kSnapshot + 10;
  constexpr std::uint64_t kNext = kSnapshot + 11;
  constexpr std::uint64_t kNextAfterRest = kSnapshot + 13;
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(RowOf(kMock));
  controller().Follow(kMock, kIdle, kSize);
  EXPECT_EQ(service().queries().size(), 1U) << "idle";
  controller().Follow(kMock, kGrown, 2 * kSize);
  ASSERT_EQ(service().queries().size(), 2U);
  controller().Follow(kMock, kDuring, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 2U) << "one at a time";
  Complete(RowOf(kMock));  // One snapshot arrived during it: a rest of two.
  controller().Follow(kMock, kInsideRest, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 2U) << "inside the rest";
  controller().Follow(kMock, kAfterRest, 3 * kSize);
  EXPECT_EQ(service().queries().size(), 3U);

  controller().Follow(kOther, kNext, std::nullopt);
  Complete(RowOf(kOther));
  EXPECT_EQ(service().queries().size(), 4U);
  controller().Follow(kOther, kNextAfterRest, std::nullopt);
  EXPECT_EQ(service().queries().size(), 5U) << "no size to compare";
}

// A query takes System's views from a rundown up to one process list update old.
TEST_F(ProcessModulesControllerTest, AQueryReusesViewsForTheListsUpdateInterval) {
  constexpr std::chrono::milliseconds kInterval{2000};
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(RowOf(kMock));
  controller().SetRefreshInterval(kInterval);
  controller().Follow(kMock, kSnapshot + kRests, 2 * kSize);
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().front().views_reuse, std::chrono::milliseconds{0}) << "not set";
  EXPECT_EQ(service().queries().back().views_reuse, kInterval);
}

TEST_F(ProcessModulesControllerTest, AnotherProcessCancelsTheQueryAndAReuseIsLeftOut) {
  controller().SetVisible(true);
  controller().Follow(kOther, kSnapshot, kSize);
  controller().Follow(kMock, kSnapshot, kSize);
  EXPECT_EQ(service().cancels(), 1);
  // Rows the live query would keep: only the generation drops them.
  Complete(RowOf(kMock), 0);
  EXPECT_EQ(view().row_count(), 0U) << "the canceled query's result is dropped";
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  Complete(RowOf(kReused), 1);
  EXPECT_EQ(view().row_count(), 0U) << "another process with the PID";
  EXPECT_EQ(view().state().found, 0U);
  controller().Follow(std::nullopt, kSnapshot, std::nullopt);
  EXPECT_EQ(view().state().process, std::nullopt);
  EXPECT_EQ(view().state().search, SearchState::kIdle);
}

TEST_F(ProcessModulesControllerTest, AHiddenPaneQueriesTheNewestSelectionWhenShown) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(RowOf(kMock));
  controller().SetVisible(false);
  controller().Follow(kOther, kSnapshot + 1, kSize);
  EXPECT_EQ(service().queries().size(), 1U);
  controller().SetVisible(true);
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(service().queries().back().pid, kOther.pid);
}

// A query that ended canceled runs again at once. One that failed says so, keeps the rows shown and
// runs again for another size.
TEST_F(ProcessModulesControllerTest, ACanceledQueryRunsAgainAndAFailedOneKeepsTheRows) {
  const Error failed = Error::Win32(kErrorAccessDenied, L"mock open");
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(std::unexpected(Error::Win32(services::kErrorCancelled, L"mock cancel")));
  ASSERT_EQ(service().queries().size(), 2U);
  EXPECT_EQ(view().state().search, SearchState::kSearching);
  EXPECT_TRUE(view().state().failure.empty());
  EXPECT_EQ(view().state().background_count, 1U);
  Complete(RowOf(kMock));
  ASSERT_EQ(view().row_count(), 1U);

  controller().Follow(kMock, kSnapshot + kRests, 2 * kSize);
  ASSERT_EQ(service().queries().size(), 3U);
  Complete(std::unexpected(failed));
  EXPECT_EQ(view().state().search, SearchState::kFailed);
  EXPECT_EQ(view().state().failure, failed.ToString());
  EXPECT_EQ(view().state().background_count, 0U);
  EXPECT_EQ(view().row_count(), 1U);
  EXPECT_EQ(service().queries().size(), 3U) << "not again for the same size";
  controller().Follow(kMock, kSnapshot + (2 * kRests), 3 * kSize);
  EXPECT_EQ(service().queries().size(), 4U);
}

TEST_F(ProcessModulesControllerTest, StopCancelsAndDisablesCopyPath) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  controller().Stop();
  EXPECT_EQ(service().cancels(), 1);
  EXPECT_FALSE(view().state().enablement.enabled(ProcessModuleCommand::kCopyPath));
  EXPECT_EQ(view().state().search, SearchState::kCanceled);
  Complete(RowOf(kMock));
  EXPECT_EQ(view().row_count(), 0U);
  controller().Follow(kOther, kSnapshot, kSize);
  EXPECT_EQ(service().queries().size(), 1U);
}

// The modules of `process`, one per path, at bases from 1 on.
[[nodiscard]] services::ModuleSearchResult Files(const ProcessKey& process,
                                                 const std::vector<std::wstring>& nt_paths) {
  auto rows = std::make_shared<std::vector<services::FoundModule>>();
  for (const std::wstring& path : nt_paths) {
    services::FoundModule row;
    row.row.process = process;
    row.row.base = rows->size() + 1;
    row.row.nt_path = path;
    row.path = path;
    rows->push_back(row);
  }
  const std::size_t count = rows->size();
  return {.rows = std::move(rows), .modules = count, .processes = 1, .failures = {}, .taken = {}};
}

// `result` with every row at base 1.
[[nodiscard]] services::ModuleSearchResult AtBaseOne(services::ModuleSearchResult result) {
  auto rows = std::make_shared<std::vector<services::FoundModule>>(*result.rows);
  for (services::FoundModule& row : *rows) {
    row.row.base = 1;
  }
  result.rows = std::move(rows);
  return result;
}

// Only with the option on, and only the rows on screen, as the files Windows names. A requery asks
// nothing again, and another file at a base is asked for anew.
TEST_F(ProcessModulesControllerTest, TheSignaturesOfTheRowsOnScreenAreChecked) {
  constexpr const wchar_t* kFirst = L"\\Device\\mock\\a.dll";
  constexpr const wchar_t* kSecond = L"\\Device\\mock\\b.dll";
  constexpr const wchar_t* kThird = L"\\Device\\mock\\c.dll";
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(Files(kMock, {kFirst, kSecond}));
  controller().ShowOnScreen(0, 1);
  EXPECT_EQ(files().requests(), 0);
  controller().SetSignatures({.verify = true, .online = true});
  EXPECT_TRUE(view().state().verify_signatures);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kFirst});
  EXPECT_EQ(view().state().files_left, 1U);
  EXPECT_EQ(controller().busy_count(), 0U);
  Answer(kFirst, L"mock a");
  const snapshot::FileRowKey first{.process = kMock, .base = 1};
  ASSERT_NE(snapshot::FindFacts(view().state().files.get(), first), nullptr);
  controller().ShowOnScreen(1, 2);
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kSecond});

  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  Complete(Files(kMock, {kThird, kSecond}));
  EXPECT_EQ(files().paths(), std::vector<std::wstring>{kSecond}) << "the request goes on";
  controller().ShowOnScreen(0, 2);
  EXPECT_EQ(files().paths(), (std::vector<std::wstring>{kSecond, kThird}));
  EXPECT_EQ(snapshot::FindFacts(view().state().files.get(), first), nullptr) << "of another file";
  controller().StopFiles();
  EXPECT_TRUE(files().paths().empty());
  controller().SetVisible(false);
  controller().SetSignatures({.verify = false, .online = true});
  EXPECT_FALSE(view().state().verify_signatures);
}

TEST_F(ProcessModulesControllerTest, VerifySignatureGivesANoticeAndKeepsItsResult) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  const services::ModuleSearchResult result = Files(kMock, {L"\\Device\\mock\\a.dll"});
  Complete(result);
  controller().VerifySignature(result.rows->front());
  ASSERT_EQ(files().verified().size(), 1U);
  EXPECT_EQ(files().verified().front().first.nt_path, L"\\Device\\mock\\a.dll");
  CompleteVerify(SignedFacts(L"Mock Signer"));
  EXPECT_EQ(notices().notices().back().detail, L"a.dll: verified: Mock Signer");
  EXPECT_NE(snapshot::FindFacts(view().state().files.get(), {.process = kMock, .base = 1}),
            nullptr);
}

// A row scrolled away loses the facts of its file when another file comes to its base; a row on
// screen has its file opened again after each query, and a file replaced at the same path is
// checked again.
TEST_F(ProcessModulesControllerTest, AnotherFileAtABaseHasNoFactsOfTheOldOne) {
  constexpr const wchar_t* kFirst = L"\\Device\\mock\\a.dll";
  constexpr const wchar_t* kSecond = L"\\Device\\mock\\b.dll";
  constexpr const wchar_t* kEvil = L"\\Device\\mock\\evil.dll";
  constexpr std::uint64_t kSigned = 1;
  constexpr std::uint64_t kReplaced = 2;
  const snapshot::FileRowKey first{.process = kMock, .base = 1};
  controller().SetVisible(true);
  controller().SetSignatures({.verify = true, .online = true});
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(Files(kMock, {kFirst, kSecond}));
  controller().ShowOnScreen(0, 1);
  files().Answer({{kFirst, FromFile(SignedFacts(L"mock a"), kSigned)}});
  controller().ShowOnScreen(1, 1);
  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  Complete(Files(kMock, {kEvil, kSecond}));
  EXPECT_EQ(snapshot::FindFacts(view().state().files.get(), first), nullptr) << "off screen";

  controller().ShowOnScreen(0, 1);
  files().Answer({{kEvil, FromFile(SignedFacts(L"mock evil"), kSigned)}});
  controller().Follow(kMock, kSnapshot + 4 * kSnapshot, kSize + 2);
  Complete(Files(kMock, {kEvil, kSecond}));
  ASSERT_EQ(files().open().size(), 1U);
  EXPECT_FALSE(files().open().front().wants.any()) << "the identity of the row on screen";
  files().Answer({{kEvil, FromFile(SignedFacts(L"mock evil"), kReplaced)}});
  ASSERT_EQ(files().open().size(), 1U);
  EXPECT_TRUE(files().open().front().wants.signature) << "the same path, another file";
  ASSERT_NE(snapshot::FindFacts(view().state().files.get(), first), nullptr);
  EXPECT_EQ(SignerIn(*snapshot::FindFacts(view().state().files.get(), first)), L"mock evil")
      << "shown until the answer";
}

// A check that ends after a query put another file at its base gives that row nothing.
TEST_F(ProcessModulesControllerTest, ACheckThatEndsAfterAnotherFileCameLeavesItAlone) {
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  const services::ModuleSearchResult result = Files(kMock, {L"\\Device\\mock\\a.dll"});
  Complete(result);
  controller().VerifySignature(result.rows->front());
  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  Complete(Files(kMock, {L"\\Device\\mock\\b.dll"}));
  CompleteVerify(SignedFacts(L"Mock Signer"));
  EXPECT_EQ(snapshot::FindFacts(view().state().files.get(), {.process = kMock, .base = 1}),
            nullptr);
}

// A requery with more modules keeps a verdict by hand: the lookup reads the new result's index.
TEST_F(ProcessModulesControllerTest, AVerdictAtALaterBaseStaysAfterARequery) {
  constexpr const wchar_t* kFirst = L"\\Device\\mock\\z.dll";
  constexpr const wchar_t* kSecond = L"\\Device\\mock\\a.dll";
  const snapshot::FileRowKey second{.process = kMock, .base = 2};
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  Complete(Files(kMock, {kFirst}));
  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  const services::ModuleSearchResult result = Files(kMock, {kFirst, kSecond});
  Complete(result);
  controller().VerifySignature(result.rows->at(1));
  CompleteVerify(SignedFacts(L"Mock Signer"));
  ASSERT_NE(snapshot::FindFacts(view().state().files.get(), second), nullptr);
  controller().Follow(kMock, kSnapshot + 4 * kSnapshot, kSize + 2);
  Complete(Files(kMock, {kFirst, kSecond, L"\\Device\\mock\\c.dll"}));
  EXPECT_NE(snapshot::FindFacts(view().state().files.get(), second), nullptr);
}

// A requery with fewer modules keeps the verdict of a module still in it.
TEST_F(ProcessModulesControllerTest, AShorterRequeryKeepsAVerdictStillInIt) {
  constexpr const wchar_t* kFirst = L"\\Device\\mock\\z.dll";
  constexpr const wchar_t* kSecond = L"\\Device\\mock\\a.dll";
  const snapshot::FileRowKey second{.process = kMock, .base = 2};
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  const services::ModuleSearchResult result =
      Files(kMock, {kFirst, kSecond, L"\\Device\\mock\\c.dll"});
  Complete(result);
  controller().VerifySignature(result.rows->at(1));
  CompleteVerify(SignedFacts(L"Mock Signer"));
  ASSERT_NE(snapshot::FindFacts(view().state().files.get(), second), nullptr);
  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  Complete(Files(kMock, {kFirst, kSecond}));
  EXPECT_NE(snapshot::FindFacts(view().state().files.get(), second), nullptr);
}

// Two rows at one base: the facts stay while the last maps their file.
TEST_F(ProcessModulesControllerTest, TwoRowsAtABaseKeepTheFactsOfTheLast) {
  constexpr const wchar_t* kFirst = L"\\Device\\mock\\a.dll";
  constexpr const wchar_t* kSecond = L"\\Device\\mock\\b.dll";
  const snapshot::FileRowKey first{.process = kMock, .base = 1};
  controller().SetVisible(true);
  controller().Follow(kMock, kSnapshot, kSize);
  const services::ModuleSearchResult result = Files(kMock, {kFirst});
  Complete(result);
  controller().VerifySignature(result.rows->front());
  CompleteVerify(SignedFacts(L"Mock Signer"));
  controller().Follow(kMock, kSnapshot + 2 * kSnapshot, kSize + 1);
  Complete(AtBaseOne(Files(kMock, {kSecond, kFirst})));
  EXPECT_NE(snapshot::FindFacts(view().state().files.get(), first), nullptr);
  controller().Follow(kMock, kSnapshot + 4 * kSnapshot, kSize + 2);
  Complete(AtBaseOne(Files(kMock, {kFirst, kSecond})));
  EXPECT_EQ(snapshot::FindFacts(view().state().files.get(), first), nullptr);
}

}  // namespace
}  // namespace qi::controllers
