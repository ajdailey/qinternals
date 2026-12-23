// ModulesCommand: the arguments reaching the query, the rows and failures printed once the search
// completes, and the exit codes.

#include "qi/cli/modules_command.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cli_texts.h"
#include "qi/common/error.h"
#include "qi/native/values.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/module_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/workers/dispatcher.h"

namespace qi::cli {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kMockPid = 4;
constexpr std::uint64_t kMockBase = 0x1000;

// A ModuleService whose Search posts `result` at once.
class FakeService final : public services::ModuleService {
 public:
  FakeService(workers::Dispatcher& dispatcher, Result<services::ModuleSearchResult> result)
      : dispatcher_(&dispatcher), result_(std::move(result)) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    if (regex && pattern == L"(") {
      return query::RegexError{.problem = query::RegexProblem::kUnbalancedParenthesis, .offset = 0};
    }
    return std::nullopt;
  }
  services::Ticket Search(services::ModuleQuery query,
                          std::optional<services::ModuleOrder> /*order*/, std::uint64_t generation,
                          services::BusyGuard busy,
                          services::Updates<services::ModuleCheckProgress> /*progress*/,
                          services::Completion<services::ModuleSearchResult> done) override {
    query_ = std::move(query);
    ++searches_;
    dispatcher_->Post(L"mock result", [busy = std::move(busy), done = std::move(done), generation,
                                       result = result_]() mutable {
      busy.Release();
      done(generation, std::move(result));
    });
    return services::Ticket([this] { ++cancels_; });
  }

  // qi modules sorts nothing, sets no interval and ends after one search.
  services::Ticket Sort(std::shared_ptr<const std::vector<services::FoundModule>> /*rows*/,
                        services::ModuleOrder /*order*/, std::uint64_t /*generation*/,
                        services::BusyGuard /*busy*/,
                        services::Completion<std::vector<std::uint32_t>> /*done*/) override {
    return {};
  }
  void Discard(std::shared_ptr<const std::vector<services::FoundModule>> /*rows*/) override {}
  services::Ticket RunEvery(std::chrono::milliseconds /*period*/, std::uint64_t /*generation*/,
                            services::Tick /*tick*/) override {
    return {};
  }

  [[nodiscard]] const services::ModuleQuery& query() const noexcept { return query_; }
  [[nodiscard]] int searches() const noexcept { return searches_; }

 private:
  workers::Dispatcher* dispatcher_;
  Result<services::ModuleSearchResult> result_;
  services::ModuleQuery query_;
  int searches_ = 0;
  int cancels_ = 0;
};

[[nodiscard]] services::ModuleSearchResult MockResult() {
  services::FoundModule module;
  module.process_name = L"System";
  module.path = L"C:\\Windows\\system32\\ntoskrnl.exe";
  module.row.process = {.pid = kMockPid, .create_time = 1};
  module.row.base = kMockBase;
  module.row.nt_path = L"\\SystemRoot\\system32\\ntoskrnl.exe";
  return services::ModuleSearchResult{
      .rows = std::make_shared<const std::vector<services::FoundModule>>(1, module),
      .modules = 1,
      .processes = 1,
      .failures = {services::ModuleFailure{.process = {.pid = 1, .create_time = 1},
                                           .process_name = L"mock.exe",
                                           .error = L"mock error"}},
      .system_views = {.unnamed = 2},
      .taken = {}};
}

struct Printed {
  std::vector<std::wstring> out;
  std::vector<std::wstring> err;
};

[[nodiscard]] ModulesCommand MakeCommand(log::ModulesArguments arguments,
                                         const std::shared_ptr<Printed>& printed) {
  return {std::move(arguments), test::MockModuleTexts(),
          [printed](std::wstring line) {
            printed->out.push_back(std::move(line));
            return true;
          },
          [printed](std::wstring line) {
            printed->err.push_back(std::move(line));
            return true;
          }};
}

TEST(ModulesCommandTest, PrintsCsvRowsThenTheFailuresAndExitsZero) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockResult());
  const auto printed = std::make_shared<Printed>();
  ModulesCommand command = MakeCommand(
      {.pattern = L"krnl", .regex = false, .process = L"4", .nt_paths = true, .csv = true},
      printed);
  bool finished = false;
  command.Start(service, [&finished] { finished = true; });
  EXPECT_EQ(service.query(), (services::ModuleQuery{.pattern = L"krnl",
                                                    .regex = false,
                                                    .pid = kMockPid,
                                                    .process = {},
                                                    .share_headers = true}));
  dispatcher.Drain();
  EXPECT_TRUE(finished);
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesOk);
  ASSERT_EQ(printed->out.size(), 2U);
  EXPECT_EQ(printed->out.front(), test::MockModuleTexts().csv_header);
  EXPECT_EQ(printed->out.back(),
            L"System,4,0x1000,0x0,image,,,,,,,\\SystemRoot\\system32\\ntoskrnl.exe");
  EXPECT_EQ(printed->err,
            (std::vector<std::wstring>{L"qi: mock.exe (1): mock error", L"unnamed: 2"}));
}

TEST(ModulesCommandTest, AProcessNameIsAPrefixAndAFailureExitsOne) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, std::unexpected(Error::Win32(kErrorAccessDenied, L"mock list")));
  const auto printed = std::make_shared<Printed>();
  ModulesCommand command = MakeCommand(
      {.pattern = {}, .regex = false, .process = L"explorer", .nt_paths = false, .csv = false},
      printed);
  command.Start(service, [] {});
  EXPECT_EQ(service.query().pid, std::nullopt);
  EXPECT_EQ(service.query().process, L"explorer");
  dispatcher.Drain();
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesFailed);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(printed->err, std::vector<std::wstring>{
                              L"qi: module search failed: mock list: Win32 error 5 (0x00000005)"});
}

TEST(ModulesCommandTest, ARefusedPatternExitsTwoWithoutASearch) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockResult());
  const auto printed = std::make_shared<Printed>();
  ModulesCommand command = MakeCommand(
      {.pattern = L"(", .regex = true, .process = {}, .nt_paths = false, .csv = true}, printed);
  bool finished = false;
  command.Start(service, [&finished] { finished = true; });
  EXPECT_TRUE(finished);
  EXPECT_EQ(service.searches(), 0);
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesUsage);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(printed->err,
            std::vector<std::wstring>{L"qi: invalid regular expression at character 1: unbalanced "
                                      L"parenthesis"});
}

// -u asks for the facts and the filter, -c for no network request; the facts follow the row.
TEST(ModulesCommandTest, TheSignatureOptionsReachTheQueryAndTheOutput) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockResult());
  const auto printed = std::make_shared<Printed>();
  ModulesCommand command = MakeCommand({.pattern = {},
                                        .process = {},
                                        .csv = true,
                                        .signatures = true,
                                        .unverified = true,
                                        .cache_only = true},
                                       printed);
  command.Start(service, [] {});
  EXPECT_EQ(service.query().check,
            (services::ModuleCheck{.revocation = native::RevocationMode::kCacheOnly,
                                   .unverified_only = true}));
  dispatcher.Drain();
  command.Finish();
  const ModuleTexts texts = test::MockModuleTexts();
  ASSERT_EQ(printed->out.size(), 2U);
  EXPECT_EQ(printed->out.front(), texts.csv_header + L"," + texts.facts_csv_header);
  EXPECT_TRUE(printed->out.back().ends_with(L"ntoskrnl.exe,(no file),,,,,")) << printed->out.back();
}

TEST(ModulesCommandTest, ASignatureCheckGoesOnlineUnlessTold) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, MockResult());
  const auto printed = std::make_shared<Printed>();
  ModulesCommand command = MakeCommand({.pattern = {}, .process = {}, .signatures = true}, printed);
  command.Start(service, [] {});
  EXPECT_EQ(service.query().check,
            (services::ModuleCheck{.revocation = native::RevocationMode::kOnline,
                                   .unverified_only = false}));
  command.Finish();
  // -c alone asks for nothing.
  ModulesCommand plain = MakeCommand({.pattern = {}, .process = {}, .cache_only = true}, printed);
  plain.Start(service, [] {});
  EXPECT_EQ(service.query().check, std::nullopt);
  plain.Finish();
}

}  // namespace
}  // namespace qi::cli
