// HandlesCommand: rows printed as their batches arrive, the exit codes, and, in a child process,
// Ctrl+C through the console handler stopping the controller on the dispatcher thread.

#include "qi/cli/handles_command.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "cli_texts.h"
#include "qi/common/error.h"
#include "qi/controllers/handles_controller.h"
#include "qi/native/console_control.h"
#include "qi/query/regex_error.h"
#include "qi/services/busy.h"
#include "qi/services/handle_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/console_dispatcher.h"
#include "qi/workers/dispatcher.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::cli {
namespace {

using std::chrono::milliseconds;

constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kMockPid = 4;
constexpr milliseconds kChildBound{60000};

// A HandleService whose Search posts `batch` and `result` at once, or nothing when `stalls`; it
// records the thread of each call and each cancel.
class FakeService final : public services::HandleService {
 public:
  FakeService(workers::Dispatcher& dispatcher, std::vector<services::FoundHandle> rows,
              Result<services::HandleSearchResult> result, bool stalls = false)
      : dispatcher_(&dispatcher),
        rows_(std::move(rows)),
        result_(std::move(result)),
        stalls_(stalls) {}

  [[nodiscard]] std::optional<query::RegexError> CheckPattern(std::wstring_view pattern,
                                                              bool regex) const override {
    if (regex && pattern == L"(") {
      return query::RegexError{.problem = query::RegexProblem::kUnbalancedParenthesis, .offset = 0};
    }
    return std::nullopt;
  }
  services::Ticket Search(services::HandleQuery query, std::uint64_t generation,
                          services::BusyGuard busy,
                          services::Updates<services::HandleBatch> batches,
                          services::Completion<services::HandleSearchResult> done) override {
    query_ = std::move(query);
    search_thread_ = std::this_thread::get_id();
    if (!stalls_) {
      dispatcher_->Post(
          L"mock result", [batches = std::move(batches), generation, rows = rows_]() mutable {
            batches(generation,
                    services::HandleBatch{.rows = rows, .done = rows.size(), .total = rows.size()});
          });
      dispatcher_->Post(L"mock result", [busy = std::move(busy), done = std::move(done), generation,
                                         result = result_]() mutable {
        busy.Release();
        done(generation, std::move(result));
      });
    } else {
      held_busy_ = std::move(busy);
    }
    return services::Ticket([this] { ++cancels_; });
  }
  // qi handles neither sorts nor refreshes.
  services::Ticket Sort(std::shared_ptr<const std::vector<services::FoundHandle>> /*rows*/,
                        services::HandleOrder /*order*/, std::uint64_t /*generation*/,
                        services::BusyGuard /*busy*/,
                        services::Completion<std::vector<std::uint32_t>> /*done*/) override {
    ADD_FAILURE() << "qi handles sorted";
    return {};
  }
  void Discard(std::shared_ptr<const std::vector<services::FoundHandle>> /*rows*/) override {}
  services::Ticket RunEvery(milliseconds /*period*/, std::uint64_t /*generation*/,
                            services::Tick /*tick*/) override {
    ADD_FAILURE() << "qi handles started a timer";
    return {};
  }

  [[nodiscard]] const services::HandleQuery& query() const noexcept { return query_; }
  [[nodiscard]] std::thread::id search_thread() const noexcept { return search_thread_; }
  [[nodiscard]] int cancels() const noexcept { return cancels_; }

 private:
  workers::Dispatcher* dispatcher_;
  std::vector<services::FoundHandle> rows_;
  Result<services::HandleSearchResult> result_;
  bool stalls_;
  services::HandleQuery query_;
  std::thread::id search_thread_;
  services::BusyGuard held_busy_;
  int cancels_ = 0;
};

[[nodiscard]] services::FoundHandle MockRow() {
  services::FoundHandle row;
  row.process = {.pid = kMockPid, .create_time = 1};
  row.process_name = L"System";
  row.type = L"Key";
  row.name = L"HKLM\\SOFTWARE";
  row.nt_name = L"\\REGISTRY\\MACHINE\\SOFTWARE";
  return row;
}

struct Printed {
  std::vector<std::wstring> out;
  std::vector<std::wstring> err;
};

[[nodiscard]] HandlesCommand MakeCommand(log::HandlesArguments arguments,
                                         const std::shared_ptr<Printed>& printed) {
  return {std::move(arguments), test::MockTexts(),
          [printed](std::wstring line) {
            printed->out.push_back(std::move(line));
            return true;
          },
          [printed](std::wstring line) {
            printed->err.push_back(std::move(line));
            return true;
          }};
}

TEST(HandlesCommandTest, PrintsCsvRowsAndExitsZero) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, {MockRow()}, services::HandleSearchResult{});
  const auto printed = std::make_shared<Printed>();
  HandlesCommand command = MakeCommand({.pattern = L"software",
                                        .regex = false,
                                        .process = L"4",
                                        .type = L"Key",
                                        .unnamed = true,
                                        .nt_paths = true,
                                        .csv = true},
                                       printed);
  bool finished = false;
  command.Start(service, [&finished] { finished = true; });
  EXPECT_EQ(service.query(), (services::HandleQuery{.pattern = L"software",
                                                    .regex = false,
                                                    .type = L"Key",
                                                    .unnamed = true,
                                                    .pid = kMockPid,
                                                    .process = {}}));
  dispatcher.Drain();
  EXPECT_TRUE(finished);
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesOk);
  EXPECT_EQ(printed->out, (std::vector<std::wstring>{
                              L"Process,PID,Handle,Type,Access,Object,Name",
                              L"System,4,0x0,Key,0x00000000,0x0,\\REGISTRY\\MACHINE\\SOFTWARE"}));
  EXPECT_TRUE(printed->err.empty());
}

TEST(HandlesCommandTest, AProcessNameIsAPrefixAndAFailureExitsOne) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, {},
                      std::unexpected(Error::Win32(kErrorAccessDenied, L"mock table")));
  const auto printed = std::make_shared<Printed>();
  HandlesCommand command = MakeCommand({.pattern = {},
                                        .regex = false,
                                        .process = L"explorer",
                                        .type = {},
                                        .unnamed = false,
                                        .nt_paths = false,
                                        .csv = false},
                                       printed);
  command.Start(service, [] {});
  EXPECT_EQ(service.query().pid, std::nullopt);
  EXPECT_EQ(service.query().process, L"explorer");
  dispatcher.Drain();
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesFailed);
  EXPECT_EQ(printed->err, std::vector<std::wstring>{
                              L"qi: handle search failed: mock table: Win32 error 5 (0x00000005)"});
}

// A failed write (stdout closed by its reader) cancels the search and exits 1.
TEST(HandlesCommandTest, AFailedWriteCancelsTheSearch) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, {MockRow(), MockRow()}, services::HandleSearchResult{});
  std::size_t writes = 0;
  HandlesCommand command(
      {}, test::MockTexts(),
      [&writes](const std::wstring& /*line*/) {
        ++writes;
        return false;
      },
      [](const std::wstring& /*line*/) { return true; });
  command.Start(service, [] {});
  dispatcher.Drain();
  command.Finish();
  EXPECT_EQ(writes, 1U);
  EXPECT_EQ(service.cancels(), 1);
  EXPECT_EQ(command.exit_code(), kHandlesFailed);
}

TEST(HandlesCommandTest, ARefusedPatternExitsTwoWithoutSearching) {
  test_support::ManualDispatcher dispatcher;
  FakeService service(dispatcher, {}, services::HandleSearchResult{});
  const auto printed = std::make_shared<Printed>();
  HandlesCommand command = MakeCommand({.pattern = L"(",
                                        .regex = true,
                                        .process = {},
                                        .type = {},
                                        .unnamed = false,
                                        .nt_paths = false,
                                        .csv = true},
                                       printed);
  bool finished = false;
  command.Start(service, [&finished] { finished = true; });
  EXPECT_TRUE(finished);
  EXPECT_EQ(service.search_thread(), std::thread::id());
  command.Finish();
  EXPECT_EQ(command.exit_code(), kHandlesUsage);
  EXPECT_TRUE(printed->out.empty());
  EXPECT_EQ(printed->err,
            std::vector<std::wstring>{
                L"qi: invalid regular expression at character 1: unbalanced parenthesis"});
}

// Child: qi.exe's arrangement with a search that never ends. Ctrl+C runs the shutdown on the
// system's handler thread; its step 1 closes the dispatcher, and the dispatcher thread then stops
// the controller.
TEST(HandlesCtrlCChild, DISABLED_StopsTheController) {
  ASSERT_NE(SetConsoleCtrlHandler(nullptr, FALSE), 0);  // Ctrl+C can be ignored by inheritance.
  test_support::RecordingLogSink log(true);
  workers::Workers workers({}, log);
  workers::ConsoleDispatcher dispatcher;
  workers.AddShutdownStep(workers::Phase::kStopNew, L"dispatcher",
                          [&dispatcher] { dispatcher.Close(); });
  Result<native::ConsoleControlHandler> handler = native::ConsoleControlHandler::Install(
      [&workers](native::ConsoleEvent event) { workers.Shutdown(workers::TriggerFor(event)); });
  ASSERT_TRUE(handler.has_value());
  FakeService service(dispatcher, {}, services::HandleSearchResult{}, true);
  const auto printed = std::make_shared<Printed>();
  HandlesCommand command = MakeCommand({}, printed);
  command.Start(service, [&dispatcher] { dispatcher.Close(); });
  ASSERT_NE(command.controller(), nullptr);
  EXPECT_EQ(command.controller()->state().search, controllers::SearchState::kSearching);
  ASSERT_NE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0), 0);
  dispatcher.Run();
  command.Finish();
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(service.search_thread(), std::this_thread::get_id());
  EXPECT_EQ(service.cancels(), 1);
  const controllers::HandlesState& state = command.controller()->state();
  EXPECT_EQ(state.search, controllers::SearchState::kCanceled);
  EXPECT_FALSE(state.enablement.enabled(controllers::HandleCommand::kSearch));
  EXPECT_EQ(command.exit_code(), kHandlesFailed);
  EXPECT_EQ(log.Count(L"INFO shutdown: Ctrl+C"), 1U);
}

TEST(HandlesCommandTest, CtrlCStopsTheControllerOnTheDispatcherThread) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"HandlesCtrlCChild", L"StopsTheController"),
      kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  EXPECT_EQ(child->exit_code, 0U) << child->output;
  EXPECT_NE(child->output.find("INFO shutdown: Ctrl+C"), std::string::npos) << child->output;
}

}  // namespace
}  // namespace qi::cli
