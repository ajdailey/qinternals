// The ModuleService on Workers with a ManualDispatcher and this system's sources: one completion
// with this process's modules, the busy count back to 0, a refused pattern; ModuleFilter's rules.

#include "qi/services/module_service.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "module_filter.h"
#include "qi/common/expected.h"
#include "qi/native/probes.h"
#include "qi/native/text.h"
#include "qi/query/regex.h"
#include "qi/services/busy.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;
using test_support::ManualDispatcher;
using test_support::RecordingLogSink;

constexpr milliseconds kBound{60000};
constexpr milliseconds kPoll{100};
constexpr std::uint64_t kGeneration = 9;
constexpr std::uint32_t kErrorTimeout = 1460;  // ERROR_TIMEOUT

// Workers, the dispatcher and the service, shut down before the service is destroyed.
class ModuleServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    report_ = native::RunProbes();
    service_ = MakeModuleService(
        {.workers = &workers_, .dispatcher = &dispatcher_, .log = &log_, .report = &report_});
  }
  void TearDown() override { workers_.Shutdown(workers::Trigger::kRunEnd); }

  // Searches with `query` and drains until the completion.
  [[nodiscard]] Result<ModuleSearchResult> Search(const ModuleQuery& query) {
    auto result = std::make_shared<Result<ModuleSearchResult>>(
        std::unexpected(Error::Win32(kErrorTimeout, L"no completion")));
    auto completed = std::make_shared<bool>(false);
    const Ticket ticket = service_->Search(
        query, kGeneration, ActivityCounts::Enter(counts_, 0, Busy::kBusy),
        [result, completed](std::uint64_t generation, Result<ModuleSearchResult> done) {
          EXPECT_EQ(generation, kGeneration);
          *result = std::move(done);
          *completed = true;
        });
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    while (!*completed && std::chrono::steady_clock::now() < deadline) {
      if (dispatcher_.WaitForPost(kPoll)) {
        dispatcher_.Drain();
      }
    }
    return *result;
  }

  [[nodiscard]] std::size_t busy() const { return counts_->busy(); }
  [[nodiscard]] ModuleService& service() { return *service_; }

 private:
  RecordingLogSink log_;
  workers::Workers workers_{{}, log_};
  ManualDispatcher dispatcher_;
  native::ProbeReport report_;
  std::unique_ptr<ModuleService> service_;
  std::shared_ptr<ActivityCounts> counts_ = std::make_shared<ActivityCounts>(1);
};

TEST_F(ModuleServiceTest, ListsThisProcessesNtdllByItsPath) {
  const Result<ModuleSearchResult> result = Search(ModuleQuery{.pattern = L"\\NTDLL.DLL",
                                                               .regex = false,
                                                               .pid = GetCurrentProcessId(),
                                                               .process = L"QI_SERVICES"});
  ASSERT_TRUE(result) << result.error().ToString();
  EXPECT_EQ(busy(), 0U);
  EXPECT_EQ(result->processes, 1U);
  EXPECT_TRUE(result->failures.empty());
  ASSERT_EQ(result->rows->size(), 1U);
  const FoundModule& ntdll = result->rows->front();
  EXPECT_EQ(ntdll.row.process.pid, GetCurrentProcessId());
  EXPECT_TRUE(native::EqualsIgnoringCase(ntdll.process_name.substr(0, 11), L"qi_services"));
  EXPECT_EQ(ntdll.row.kind, snapshot::ModuleKind::kImage);
  EXPECT_EQ(ntdll.row.lists, snapshot::LoaderMembership::kNative);
  EXPECT_EQ(ntdll.path.substr(1, 2), L":\\");
}

TEST_F(ModuleServiceTest, ARefusedPatternFailsTheSearch) {
  EXPECT_TRUE(service().CheckPattern(L"a(", true).has_value());
  EXPECT_FALSE(service().CheckPattern(L"a(", false).has_value());
  const Result<ModuleSearchResult> result = Search(
      ModuleQuery{.pattern = L"a(", .regex = true, .pid = GetCurrentProcessId(), .process = {}});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code(), kErrorInvalidParameter);
  EXPECT_EQ(busy(), 0U);
}

[[nodiscard]] FoundModule Module(const std::wstring& path, const std::wstring& nt_path) {
  FoundModule module;
  module.row.nt_path = nt_path;
  module.path = path;
  return module;
}

TEST(ModuleFilterTest, MatchesThePathOrTheNtPath) {
  const auto fold = std::make_shared<const query::CaseTable>(native::UpperCaseTable());
  const FoundModule module =
      Module(L"C:\\mock\\Mock.dll", L"\\Device\\HarddiskVolume3\\mock\\Mock.dll");
  const auto shows = [&fold, &module](const ModuleQuery& query) {
    return detail::ModuleFilter::Make(query, fold).value().Shows(module, std::stop_token());
  };
  EXPECT_TRUE(shows(ModuleQuery{}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"mock.DLL", .regex = false, .pid = {}, .process = {}}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"harddisk", .regex = false, .pid = {}, .process = {}}));
  EXPECT_FALSE(shows(ModuleQuery{.pattern = L"other", .regex = false, .pid = {}, .process = {}}));
  EXPECT_TRUE(shows(ModuleQuery{.pattern = L"^c:\\\\", .regex = true, .pid = {}, .process = {}}));
  EXPECT_TRUE(
      shows(ModuleQuery{.pattern = L"^\\\\device", .regex = true, .pid = {}, .process = {}}));
  EXPECT_FALSE(shows(ModuleQuery{.pattern = L"^mock", .regex = true, .pid = {}, .process = {}}));
  EXPECT_FALSE(detail::ModuleFilter::Make(
                   ModuleQuery{.pattern = L"a(", .regex = true, .pid = {}, .process = {}}, fold)
                   .has_value());
}

// One filter matches many rows with one compiled pattern and one workspace.
TEST(ModuleFilterTest, OneFilterServesManyRows) {
  const auto fold = std::make_shared<const query::CaseTable>(native::UpperCaseTable());
  const auto filter = detail::ModuleFilter::Make(
      ModuleQuery{.pattern = L"\\.dll$", .regex = true, .pid = {}, .process = {}}, fold);
  ASSERT_TRUE(filter.has_value());
  constexpr int kRows = 100;
  for (int i = 0; i < kRows; ++i) {
    EXPECT_TRUE(filter->Shows(Module(L"C:\\mock\\a.dll", L""), std::stop_token()));
    EXPECT_FALSE(filter->Shows(Module(L"C:\\mock\\a.exe", L""), std::stop_token()));
  }
}

}  // namespace
}  // namespace qi::services
