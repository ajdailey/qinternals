// The HandleService on Workers with a ManualDispatcher and this system's sources: batches then one
// completion, the busy count back to 0, cancel and a refused pattern; HandleFilter's rules; and
// SortHandles.

#include "qi/services/handle_service.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "handle_filter.h"
#include "qi/common/expected.h"
#include "qi/native/probes.h"
#include "qi/services/busy.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using test_support::HandleCountGuard;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;

constexpr milliseconds kBound{60000};
constexpr milliseconds kPoll{100};
constexpr std::uint64_t kGeneration = 7;
constexpr std::uint32_t kErrorTimeout = 1460;  // ERROR_TIMEOUT

// Workers, the dispatcher and the service, shut down before the service is destroyed.
class HandleServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    report_ = native::RunProbes();
    service_ = MakeHandleService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_, .report = &report_});
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  struct Outcome {
    std::vector<HandleBatch> batches;
    Result<HandleSearchResult> result =
        std::unexpected(Error::Win32(kErrorTimeout, L"no completion"));
    bool completed = false;
  };

  // Searches with `query`, drains until the completion, and returns what arrived.
  [[nodiscard]] Outcome Search(const HandleQuery& query, bool cancel = false) {
    auto outcome = std::make_shared<Outcome>();
    Ticket ticket = service_->Search(
        query, kGeneration, ActivityCounts::Enter(counts_, 0, Busy::kBusy),
        [outcome](std::uint64_t generation, const HandleBatch& batch) {
          EXPECT_EQ(generation, kGeneration);
          EXPECT_FALSE(outcome->completed) << "a batch after the completion";
          outcome->batches.push_back(batch);
        },
        [outcome](std::uint64_t generation, Result<HandleSearchResult> result) {
          EXPECT_EQ(generation, kGeneration);
          outcome->result = std::move(result);
          outcome->completed = true;
        });
    if (cancel) {
      ticket.Cancel();
    }
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!outcome->completed && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        dispatcher_.Drain();
      }
    }
    // Anything posted after the completion fails the batch callback's expectation.
    static_cast<void>(dispatcher_.WaitForPost(kPoll));
    dispatcher_.Drain();
    return *outcome;
  }

  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }
  [[nodiscard]] HandleService& service() { return *service_; }

 private:
  RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  ManualDispatcher dispatcher_;
  native::ProbeReport report_;
  std::unique_ptr<HandleService> service_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
};

[[nodiscard]] std::vector<FoundHandle> RowsOf(const std::vector<HandleBatch>& batches) {
  std::vector<FoundHandle> rows;
  for (const HandleBatch& batch : batches) {
    rows.insert(rows.end(), batch.rows.begin(), batch.rows.end());
  }
  return rows;
}

// The second of two equal searches, after the first started the threads both use, leaves the
// handle count where it was.
TEST_F(HandleServiceTest, FindsThisProcessesNamedEvent) {
  const std::wstring object = std::format(L"QInternalsServiceTest-{}", GetCurrentProcessId());
  const HandleQuery query{.pattern = object,
                          .regex = false,
                          .type = L"event",
                          .unnamed = false,
                          .pid = GetCurrentProcessId(),
                          .process = L"QI_SERVICES"};
  ASSERT_TRUE(Search(query).completed);
  const HandleCountGuard guard;
  {
    const wil::unique_handle event(
        CreateEventW(nullptr, TRUE, FALSE, (L"Local\\" + object).c_str()));
    ASSERT_TRUE(event);
    const Outcome outcome = Search(query);
    ASSERT_TRUE(outcome.result) << outcome.result.error().ToString();
    const std::vector<FoundHandle> rows = RowsOf(outcome.batches);
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows.front().type, L"Event");
    EXPECT_EQ(rows.front().process.pid, GetCurrentProcessId());
    EXPECT_TRUE(rows.front().name.ends_with(object)) << rows.front().name;
    const HandleSearchResult& result = *outcome.result;
    EXPECT_EQ(result.found, 1U);
    EXPECT_GE(result.snapshot, result.searched);
    EXPECT_NE(std::ranges::find(result.types, std::wstring(L"File")), result.types.end());
    ASSERT_FALSE(outcome.batches.empty());
    EXPECT_EQ(outcome.batches.back().done, result.searched);
    EXPECT_EQ(busy(), 0U);
  }
  EXPECT_EQ(guard.Delta(), std::optional<std::int64_t>(0));
}

// A regular expression matches the drive form of a file name, and the NT form.
TEST_F(HandleServiceTest, ARegularExpressionMatchesEitherForm) {
  // This process's current directory is a File handle, with a drive form and an NT form.
  for (const wchar_t* pattern : {L"^\\\\Device\\\\HarddiskVolume\\d+\\\\", L"^[A-Z]:\\\\"}) {
    const Outcome outcome = Search({.pattern = pattern,
                                    .regex = true,
                                    .type = L"File",
                                    .unnamed = false,
                                    .pid = GetCurrentProcessId(),
                                    .process = {}});
    ASSERT_TRUE(outcome.result) << outcome.result.error().ToString();
    EXPECT_FALSE(RowsOf(outcome.batches).empty()) << pattern;
  }
}

TEST_F(HandleServiceTest, ARefusedPatternAndACancelFail) {
  const Outcome refused = Search(
      {.pattern = L"(", .regex = true, .type = {}, .unnamed = false, .pid = {}, .process = {}});
  ASSERT_TRUE(refused.completed && !refused.result);
  EXPECT_EQ(refused.result.error().code(), kErrorInvalidParameter);
  EXPECT_EQ(busy(), 0U);

  const Outcome canceled = Search({}, true);
  ASSERT_TRUE(canceled.completed && !canceled.result);
  EXPECT_EQ(canceled.result.error().code(), kErrorCancelled);
  EXPECT_EQ(busy(), 0U);
}

TEST_F(HandleServiceTest, CheckPatternRefusesOnlyABadRegularExpression) {
  EXPECT_EQ(service().CheckPattern(L"(", false), std::nullopt);
  EXPECT_EQ(service().CheckPattern(L"a|b", true), std::nullopt);
  EXPECT_EQ(
      service().CheckPattern(L"(", true),
      (query::RegexError{.problem = query::RegexProblem::kUnbalancedParenthesis, .offset = 0}));
}

TEST(HandleFilterTest, SelectsByProcessAndTypeAndShowsByName) {
  const auto filter = detail::HandleFilter::Make({.pattern = L"system32",
                                                  .regex = false,
                                                  .type = L"file",
                                                  .unnamed = false,
                                                  .pid = {},
                                                  .process = L"svc"},
                                                 nullptr);
  ASSERT_TRUE(filter);
  EXPECT_TRUE(filter->Selects({.pid = 4, .process = L"SvcHost.exe", .type = L"File"}));
  EXPECT_FALSE(filter->Selects({.pid = 4, .process = L"explorer.exe", .type = L"File"}));
  EXPECT_FALSE(filter->Selects({.pid = 4, .process = L"svchost.exe", .type = L"Key"}));
  EXPECT_FALSE(filter->Selects({.pid = 4, .process = L"sv", .type = L"File"}));
  FoundHandle found;
  found.name = L"C:\\Windows\\System32\\mock.dll";
  found.nt_name = L"\\Device\\HarddiskVolume3\\Windows\\System32\\mock.dll";
  EXPECT_TRUE(filter->Shows(found, std::stop_token()));
  found.name = L"C:\\mock";
  found.nt_name = L"\\Device\\HarddiskVolume3\\mock";
  EXPECT_FALSE(filter->Shows(found, std::stop_token()));
  // A nameless row shows only with unnamed, whatever the pattern.
  found.name.clear();
  found.reason = names::NameReason::kPendingIo;
  EXPECT_FALSE(filter->Shows(found, std::stop_token()));
  const auto unnamed = detail::HandleFilter::Make({.pattern = L"system32",
                                                   .regex = false,
                                                   .type = {},
                                                   .unnamed = true,
                                                   .pid = 8,
                                                   .process = {}},
                                                  nullptr);
  ASSERT_TRUE(unnamed);
  EXPECT_TRUE(unnamed->Shows(found, std::stop_token()));
  EXPECT_FALSE(unnamed->Selects({.pid = 4, .process = L"svchost.exe", .type = L"File"}));
}

TEST(HandleFilterTest, ARegularExpressionMatchesTheNtForm) {
  const auto filter = detail::HandleFilter::Make({.pattern = L"^\\\\Device\\\\NamedPipe\\\\",
                                                  .regex = true,
                                                  .type = {},
                                                  .unnamed = false,
                                                  .pid = {},
                                                  .process = {}},
                                                 nullptr);
  ASSERT_TRUE(filter);
  FoundHandle found;
  found.name = L"\\Device\\NamedPipe\\mock";
  found.nt_name = found.name;
  EXPECT_TRUE(filter->Shows(found, std::stop_token()));
  EXPECT_FALSE(detail::HandleFilter::Make(
      {.pattern = L"[", .regex = true, .type = {}, .unnamed = false, .pid = {}, .process = {}},
      nullptr));
}

[[nodiscard]] FoundHandle SortRow(std::uint32_t pid, std::wstring name, std::wstring nt_name) {
  FoundHandle row;
  row.process = {.pid = pid, .create_time = 1};
  row.process_name = L"mock.exe";
  row.name = std::move(name);
  row.nt_name = std::move(nt_name);
  return row;
}

// Text without case, numbers by value, the form Show NT Paths picks, and equal rows in the order
// found in both directions.
TEST(SortHandlesTest, OrdersByTheColumnAndKeepsEqualRowsInTheOrderFound) {
  constexpr std::uint32_t kLow = 8;
  constexpr std::uint32_t kMiddle = 40;
  constexpr std::uint32_t kHigh = 120;
  const std::vector<FoundHandle> rows{SortRow(kMiddle, L"b", L"\\z"), SortRow(kLow, L"A", L"\\y"),
                                      SortRow(kHigh, L"", L"\\x"), SortRow(kLow, L"a", L"\\w")};
  EXPECT_EQ(
      SortHandles(rows, {.column = HandleColumn::kName, .descending = false, .nt_paths = false}),
      (std::vector<std::uint32_t>{2, 1, 3, 0}));
  EXPECT_EQ(
      SortHandles(rows, {.column = HandleColumn::kName, .descending = true, .nt_paths = false}),
      (std::vector<std::uint32_t>{0, 1, 3, 2}));
  EXPECT_EQ(
      SortHandles(rows, {.column = HandleColumn::kName, .descending = false, .nt_paths = true}),
      (std::vector<std::uint32_t>{3, 2, 1, 0}));
  EXPECT_EQ(
      SortHandles(rows, {.column = HandleColumn::kPid, .descending = false, .nt_paths = false}),
      (std::vector<std::uint32_t>{1, 3, 0, 2}));
  EXPECT_EQ(
      SortHandles(rows, {.column = HandleColumn::kProcess, .descending = true, .nt_paths = false}),
      (std::vector<std::uint32_t>{0, 1, 2, 3}));
  EXPECT_TRUE(SortHandles({}, {}).empty());
}

}  // namespace
}  // namespace qi::services
