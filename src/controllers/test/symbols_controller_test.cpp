// SymbolsController over a fake service on a ManualDispatcher: each command's enablement, a refused
// choice, Test and Stop, a stale result after the dialog closed, Clear Cache waiting for a Test,
// the notice of the first server set, and Stop.

#include "qi/controllers/symbols_controller.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/services/symbol_service.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {
namespace {

constexpr std::uint32_t kErrorFileNotFound = 2;
[[nodiscard]] services::SymbolChoice MockChoice() {
  return {.server = L"https://mock-host/symbols", .cache = L"C:\\Mock Symbols"};
}

class FakeSymbolService final : public services::SymbolService {
 public:
  [[nodiscard]] services::SymbolChoice choice() const override { return choice_; }
  [[nodiscard]] std::wstring default_cache() const override { return L"C:\\Mock Default"; }
  void Apply(const services::SymbolChoice& choice) override {
    choice_ = choice;
    ++applied_;
  }
  services::Ticket Test(services::SymbolChoice choice, std::uint64_t generation,
                        services::BusyGuard busy,
                        services::Completion<services::SymbolTestResult> done) override {
    tested_ = std::move(choice);
    test_.Take(generation, std::move(busy), std::move(done));
    return test_.Ticket();
  }
  services::Ticket ClearCache(std::wstring cache, std::uint64_t generation,
                              services::BusyGuard busy,
                              services::Completion<services::SymbolCacheCleared> done) override {
    cleared_ = std::move(cache);
    clear_.Take(generation, std::move(busy), std::move(done));
    return clear_.Ticket();
  }
  services::Ticket OpenCache(std::wstring /*cache*/, std::uint64_t generation,
                             services::BusyGuard busy, services::Completion<void> done) override {
    open_.Take(generation, std::move(busy), std::move(done));
    return open_.Ticket();
  }

  Pending<services::SymbolTestResult>& test() noexcept { return test_; }
  Pending<services::SymbolCacheCleared>& clear() noexcept { return clear_; }
  Pending<void>& open() noexcept { return open_; }
  [[nodiscard]] int applied() const noexcept { return applied_; }
  [[nodiscard]] const services::SymbolChoice& tested() const noexcept { return tested_; }
  [[nodiscard]] const std::wstring& cleared() const noexcept { return cleared_; }

 private:
  services::SymbolChoice choice_;
  services::SymbolChoice tested_;
  std::wstring cleared_;
  Pending<services::SymbolTestResult> test_;
  Pending<services::SymbolCacheCleared> clear_;
  Pending<void> open_;
  int applied_ = 0;
};

class FakeSymbolsView final : public SymbolsView {
 public:
  void ShowSymbolsState(const SymbolsState& state) override { states_.push_back(state); }
  void OpenSymbols(const services::SymbolChoice& choice,
                   const std::wstring& default_cache) override {
    opened_.push_back(choice);
    default_cache_ = default_cache;
  }
  [[nodiscard]] const SymbolsState& last() const { return states_.back(); }
  [[nodiscard]] const std::vector<services::SymbolChoice>& opened() const { return opened_; }
  [[nodiscard]] const std::wstring& default_cache() const { return default_cache_; }

 private:
  std::vector<SymbolsState> states_;
  std::vector<services::SymbolChoice> opened_;
  std::wstring default_cache_;
};

// The controller over the fakes; all of it public, as a test's state.
struct Rig {
  void Drain() { static_cast<void>(dispatcher.Drain()); }
  [[nodiscard]] bool On(SymbolsCommand command) const {
    return view.last().enablement.enabled(command);
  }

  ThreadCheck check;
  test_support::ManualDispatcher dispatcher;
  FakeSymbolService service;
  FakeSymbolsView view;
  FakeNotices notices{check};
  SymbolsController controller{service, view, notices};
  services::SymbolChoice choice = MockChoice();
};

TEST(SymbolsControllerTest, OpenShowsTheChoiceAndEnablesTheDialogsCommands) {
  Rig rig;
  rig.controller.Start();
  EXPECT_TRUE(rig.On(SymbolsCommand::kOpen));
  EXPECT_FALSE(rig.On(SymbolsCommand::kTest));
  rig.controller.Open();
  ASSERT_EQ(rig.view.opened().size(), 1U);
  EXPECT_EQ(rig.view.default_cache(), L"C:\\Mock Default");
  EXPECT_FALSE(rig.On(SymbolsCommand::kOpen)) << "one dialog at a time";
  for (const SymbolsCommand command : {SymbolsCommand::kTest, SymbolsCommand::kClearCache,
                                       SymbolsCommand::kOpenCache, SymbolsCommand::kApply}) {
    EXPECT_TRUE(rig.On(command));
  }
  EXPECT_FALSE(rig.On(SymbolsCommand::kStopTest));
}

TEST(SymbolsControllerTest, ARefusedChoiceRunsNothingAndSaysWhy) {
  Rig rig;
  rig.controller.Open();
  const services::SymbolChoice http{.server = L"http://mock-host", .cache = rig.choice.cache};
  rig.controller.Test(http);
  EXPECT_FALSE(rig.service.test().pending());
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kRefused);
  EXPECT_EQ(rig.view.last().outcome.problem, services::SymbolChoiceProblem::kNotHttps);
  EXPECT_EQ(rig.controller.Apply(http), services::SymbolChoiceProblem::kNotHttps);
  EXPECT_EQ(rig.service.applied(), 0);
  rig.controller.ClearCache({.server = L"", .cache = L"relative"});
  EXPECT_FALSE(rig.service.clear().pending());
  EXPECT_EQ(rig.view.last().outcome.problem, services::SymbolChoiceProblem::kCacheNotLocal);
}

TEST(SymbolsControllerTest, TestIsBusyStopCancelsItAndItsResultShows) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test(rig.choice);
  ASSERT_TRUE(rig.service.test().pending());
  EXPECT_TRUE(rig.service.test().raises_busy());
  EXPECT_EQ(rig.service.tested(), rig.choice);
  EXPECT_EQ(rig.view.last().busy_count, 1U);
  EXPECT_TRUE(rig.view.last().testing);
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kTesting);
  EXPECT_FALSE(rig.On(SymbolsCommand::kTest));
  EXPECT_TRUE(rig.On(SymbolsCommand::kStopTest));
  EXPECT_FALSE(rig.On(SymbolsCommand::kClearCache)) << "a Test can be writing into the cache";
  EXPECT_TRUE(rig.On(SymbolsCommand::kApply)) << "the dialog stays usable";

  rig.controller.StopTest();
  EXPECT_EQ(rig.service.test().cancels(), 1);
  ASSERT_TRUE(rig.service.test().Complete(
      rig.dispatcher, std::unexpected(Error::Win32(services::kErrorCancelled, L"canceled"))));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kNone);
  EXPECT_EQ(rig.view.last().busy_count, 0U);
  EXPECT_TRUE(rig.On(SymbolsCommand::kTest));

  rig.controller.Test(rig.choice);
  const services::SymbolTestResult found{
      .symbol = L"NtClose", .pdb = L"ntdll.pdb", .size = 1, .downloaded = true, .took = {}};
  ASSERT_TRUE(rig.service.test().Complete(rig.dispatcher, found));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kTested);
  EXPECT_EQ(rig.view.last().outcome.test, found);

  rig.controller.Test(rig.choice);
  ASSERT_TRUE(rig.service.test().Complete(
      rig.dispatcher, std::unexpected(Error::Win32(kErrorFileNotFound, L"not on the server"))));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kTestFailed);
  EXPECT_TRUE(rig.view.last().outcome.error.contains(L"not on the server"));
}

TEST(SymbolsControllerTest, ClosingCancelsATestAndDropsItsResult) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test(rig.choice);
  rig.controller.Closed();
  EXPECT_EQ(rig.service.test().cancels(), 1);
  EXPECT_FALSE(rig.view.last().open);
  ASSERT_TRUE(rig.service.test().Complete(rig.dispatcher, services::SymbolTestResult{}));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kNone) << "a stale result";
  EXPECT_TRUE(rig.On(SymbolsCommand::kOpen));
}

TEST(SymbolsControllerTest, ClearCacheAndOpenAreBusyAndReport) {
  Rig rig;
  rig.controller.Open();
  rig.controller.ClearCache(rig.choice);
  EXPECT_EQ(rig.service.cleared(), rig.choice.cache);
  EXPECT_TRUE(rig.service.clear().raises_busy());
  EXPECT_FALSE(rig.On(SymbolsCommand::kClearCache));
  ASSERT_TRUE(rig.service.clear().Complete(rig.dispatcher,
                                           services::SymbolCacheCleared{.removed = 3, .kept = 1}));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kCleared);
  EXPECT_EQ(rig.view.last().outcome.cleared.removed, 3U);

  rig.controller.OpenCache(rig.choice);
  EXPECT_TRUE(rig.service.open().raises_busy());
  EXPECT_FALSE(rig.On(SymbolsCommand::kOpenCache));
  ASSERT_TRUE(rig.service.open().Complete(
      rig.dispatcher, std::unexpected(Error::Win32(kErrorFileNotFound, L"mock folder"))));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kOpenFailed);
  EXPECT_TRUE(rig.On(SymbolsCommand::kOpenCache));
}

TEST(SymbolsControllerTest, ACacheFolderNotCreatedHasItsOwnOutcome) {
  Rig rig;
  rig.controller.Open();
  const Error refused = Error::Win32(services::kErrorCacheNotCreated, L"mock folder");
  rig.controller.OpenCache(rig.choice);
  ASSERT_TRUE(rig.service.open().Complete(rig.dispatcher, std::unexpected(refused)));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kCacheNotCreated);
  rig.controller.Test(rig.choice);
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kTesting);
  ASSERT_TRUE(rig.service.test().Complete(rig.dispatcher, std::unexpected(refused)));
  rig.Drain();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kCacheNotCreated);
}

TEST(SymbolsControllerTest, TheFirstServerSetGivesANotice) {
  Rig rig;
  rig.controller.Open();
  EXPECT_EQ(rig.controller.Apply(rig.choice), std::nullopt);
  EXPECT_EQ(rig.service.applied(), 1);
  ASSERT_EQ(rig.notices.notices().size(), 1U);
  EXPECT_EQ(rig.notices.notices().front().kind, NoticeKind::kSymbolServerSet);
  EXPECT_EQ(rig.notices.notices().front().detail, rig.choice.server);
  EXPECT_FALSE(rig.notices.notices().front().warning);
  services::SymbolChoice other = rig.choice;
  other.server = L"https://mock-other/symbols";
  EXPECT_EQ(rig.controller.Apply(other), std::nullopt);
  EXPECT_EQ(rig.notices.notices().size(), 1U) << "only when there was none";
}

// The fields as typed: spaces trimmed, an empty cache field the default folder.
TEST(SymbolsControllerTest, TheFieldsAreTrimmedAndAnEmptyCacheIsTheDefault) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test({.server = L"  https://mock-host/symbols\t", .cache = L" "});
  EXPECT_EQ(rig.service.tested(), (services::SymbolChoice{.server = L"https://mock-host/symbols",
                                                          .cache = L"C:\\Mock Default"}));
}

// Open and Clear Cache check the cache folder only; Test and Clear Cache wait for each other.
TEST(SymbolsControllerTest, OpenAndClearIgnoreTheServerAndTestWaitsForClear) {
  Rig rig;
  rig.controller.Open();
  const services::SymbolChoice no_scheme{.server = L"msdl.microsoft.com",
                                         .cache = rig.choice.cache};
  rig.controller.OpenCache(no_scheme);
  EXPECT_TRUE(rig.service.open().pending());
  rig.controller.ClearCache(no_scheme);
  EXPECT_TRUE(rig.service.clear().pending());
  EXPECT_FALSE(rig.On(SymbolsCommand::kTest)) << "Clear Cache can delete the PDB a Test found";
  rig.controller.Test(rig.choice);
  EXPECT_FALSE(rig.service.test().pending());
  ASSERT_TRUE(rig.service.clear().Complete(rig.dispatcher, services::SymbolCacheCleared{}));
  rig.Drain();
  EXPECT_TRUE(rig.On(SymbolsCommand::kTest));
}

// A field change clears a result that no longer matches the fields, but not "Testing".
TEST(SymbolsControllerTest, AFieldChangeClearsTheResult) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test({.server = L"http://mock-host", .cache = rig.choice.cache});
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kRefused);
  rig.controller.FieldsChanged();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kNone);
  rig.controller.Test(rig.choice);
  rig.controller.FieldsChanged();
  EXPECT_EQ(rig.view.last().outcome.kind, SymbolsOutcomeKind::kTesting);
}

// A dialog reopened while the Test of a closed one drains has Stop disabled.
TEST(SymbolsControllerTest, AReopenedDialogDoesNotStopTheOldTest) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test(rig.choice);
  rig.controller.Closed();
  rig.controller.Open();
  EXPECT_FALSE(rig.On(SymbolsCommand::kStopTest));
  EXPECT_FALSE(rig.view.last().testing);
  EXPECT_FALSE(rig.On(SymbolsCommand::kTest)) << "until the old Test drains";
  ASSERT_TRUE(rig.service.test().Complete(rig.dispatcher, services::SymbolTestResult{}));
  rig.Drain();
  EXPECT_TRUE(rig.On(SymbolsCommand::kTest));
}

TEST(SymbolsControllerTest, StopDisablesEverythingAndCancels) {
  Rig rig;
  rig.controller.Open();
  rig.controller.Test(rig.choice);
  rig.controller.Stop();
  EXPECT_EQ(rig.service.test().cancels(), 1);
  for (std::size_t i = 0; i < kSymbolsCommandCount; ++i) {
    EXPECT_FALSE(rig.On(static_cast<SymbolsCommand>(i)));
  }
  rig.controller.Open();
  EXPECT_EQ(rig.view.opened().size(), 1U);
}

}  // namespace
}  // namespace qi::controllers
