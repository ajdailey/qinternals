// The admin lane's shutdown during a session's start, for each kind of counters session: the child
// process the shutdown ends, and the parent that looks for the session it left.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "counting_admin.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/manual_dispatcher.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

// The child's join bound: kStartHold is past it plus step 4's 1 s lock bound.
inline constexpr std::chrono::milliseconds kChildJoinBound{500};
inline constexpr std::chrono::milliseconds kChildBound{60000};
// The disabled test of a child's suite.
inline constexpr const wchar_t* kChildTest = L"StopsByName";

// The child: a quit while a start holds the attempt's lock past the 500 ms join. The shutdown
// reports the start's thread, step 4 stops the session by name, and the process ends with
// kShutdownIncompleteExitCode. `kind` is the session's, `make_source` gives the system's source.
template <typename Kind>
void ShutDownDuringAStart(
    std::wstring_view kind,
    const std::function<std::unique_ptr<CounterSource<typename Kind::Event>>(workers::Workers&)>&
        make_source) {
  test_support::RecordingLogSink log(true);
  workers::Workers workers({.join_bound = kChildJoinBound}, log);
  test_support::ManualDispatcher dispatcher;
  const Result<ProcessKey> self = etw::ThisProcessKey();
  ASSERT_TRUE(self.has_value());
  const std::wstring name = etw::SessionName(kind, *self);
  std::fputws(std::format(L"counted session {}\n", name).c_str(), stderr);
  std::fflush(stderr);
  Counting<Kind> counting(
      workers, dispatcher, log,
      std::make_unique<CountingSource<typename Kind::Event>>(make_source(workers), true));
  counting.Count(
      CounterSubscriber::kProcessList, kAdminInterval, kAdminGeneration,
      [](std::uint64_t /*generation*/, const CounterUpdateOf<typename Kind::Table>& /*update*/) {});
  const auto listed = [&name] {
    const Result<std::vector<std::wstring>> names = native::ListSessionNames();
    return names && std::ranges::contains(*names, name);
  };
  const auto deadline = std::chrono::steady_clock::now() + kAdminBound;
  while (!listed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kAdminPoll);
  }
  ASSERT_TRUE(listed());
  workers.Shutdown(workers::Trigger::kWindowClose);
  ADD_FAILURE() << "the shutdown returned";
}

// The text after `prefix` to the end of its line in `output`; empty when `prefix` is missing.
[[nodiscard]] inline std::string ValueAfter(const std::string& output, const std::string& prefix) {
  const std::size_t at = output.find(prefix);
  if (at == std::string::npos) {
    return {};
  }
  const std::size_t begin = at + prefix.size();
  return output.substr(begin, output.find('\n', begin) - begin);
}

[[nodiscard]] inline std::size_t Occurrences(const std::string& output, const std::string& text) {
  std::size_t count = 0;
  for (std::size_t at = output.find(text); at != std::string::npos;
       at = output.find(text, at + text.size())) {
    ++count;
  }
  return count;
}

// Runs `child_suite`'s kChildTest, which calls ShutDownDuringAStart, in a child process: it ends
// with the stop by name and leaves no session. `kind` is the session's.
template <typename Kind>
void ExpectAChildsShutdownLeavesNoSession(CountingAdminTest<Kind>& test, const std::string& kind,
                                          const wchar_t* child_suite) {
  const Result<test_support::ChildOutcome> child = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(child_suite, kChildTest), kChildBound);
  ASSERT_TRUE(child.has_value()) << ::testing::PrintToString(child.error().ToString());
  const std::string& output = child->output;
  EXPECT_EQ(child->exit_code, workers::kShutdownIncompleteExitCode) << output;
  std::string name = ValueAfter(output, "counted session ");
  if (name.ends_with('\r')) {
    name.pop_back();
  }
  ASSERT_EQ(name.rfind("QInternals-" + kind + "-", 0), 0U) << output;
  test.session_name_.assign(name.begin(), name.end());  // ASCII.
  // The start's thread, and any join task waiting on the attempt's lock.
  EXPECT_GE(Occurrences(output, "WARN shutdown: qi-io-"), 1U) << output;
  EXPECT_GE(Occurrences(output, "task '" + kind + " counters start'"), 1U) << output;
  EXPECT_EQ(Occurrences(output, "stop by name "), 1U) << output;
  EXPECT_EQ(Occurrences(output, "WARN " + kind +
                                    " counters: a session call has not returned; stop by "
                                    "name: done"),
            1U)
      << output;
  EXPECT_TRUE(test.SessionGone());
  // A child that failed or timed out leaves its session, and no later run's name matches it.
  if (test.SessionListed()) {
    const Result<void> stopped = native::StopSessionByName(test.session_name_);
    ADD_FAILURE() << "the child's session was left; stop by name: "
                  << ::testing::PrintToString(stopped ? std::wstring(L"done")
                                                      : stopped.error().ToString());
  }
}

}  // namespace qi::services::detail
