// The recent-lines ring, level filtering, the WARN count and its listener, and stderr in a child
// process.

#include "qi/log/log.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/test_support/child_process.h"

namespace qi::log {
namespace {

constexpr std::chrono::milliseconds kChildBound{60000};
constexpr int kLinesWritten = 600;
constexpr std::size_t kLongMessage = 3000;

[[nodiscard]] std::size_t CountContaining(const std::vector<std::wstring>& lines,
                                          std::wstring_view text) {
  return static_cast<std::size_t>(std::ranges::count_if(
      lines, [text](const std::wstring& line) { return line.find(text) != std::wstring::npos; }));
}

TEST(LogTest, RingKeepsTheLast500LinesEachCapped) {
  Log log({});
  log.DiscardPending();
  for (int i = 0; i < kLinesWritten; ++i) {
    log.Write(LogLevel::kInfo, L"test", std::format(L"line {}.", i));
  }
  log.Write(LogLevel::kInfo, L"test", std::wstring(kLongMessage, L'x'));
  const std::vector<std::wstring> lines = log.RecentLines();
  ASSERT_EQ(lines.size(), kRecentLineCount);
  EXPECT_TRUE(lines.front().ends_with(L"line 101.")) << lines.front();
  EXPECT_TRUE(lines.at(lines.size() - 2).ends_with(L"line 599."));
  EXPECT_EQ(lines.back().size(), kRecentLineLength);
}

TEST(LogTest, TheRingTakesInfoByDefaultAndTheDebugLevelOtherwise) {
  Log log({});
  log.DiscardPending();
  EXPECT_TRUE(log.Enabled(LogLevel::kInfo));
  EXPECT_FALSE(log.Enabled(LogLevel::kDebug));
  log.Write(LogLevel::kInfo, L"test", L"info-line");
  log.Write(LogLevel::kDebug, L"test", L"debug-line");
  EXPECT_EQ(CountContaining(log.RecentLines(), L"info-line"), 1U);
  EXPECT_EQ(CountContaining(log.RecentLines(), L"debug-line"), 0U);

  Log quiet({.debug_level = LogLevel::kError});
  quiet.DiscardPending();
  EXPECT_FALSE(quiet.Enabled(LogLevel::kWarn));
  quiet.Write(LogLevel::kWarn, L"test", L"warn-line");
  EXPECT_TRUE(quiet.RecentLines().empty());

  Log trace({.debug_level = LogLevel::kTrace});
  trace.DiscardPending();
  trace.Write(LogLevel::kTrace, L"test", L"trace-line");
  EXPECT_EQ(CountContaining(trace.RecentLines(), L"TRACE ["), 1U);
}

TEST(LogTest, PendingLinesKeepDebugEnabledUntilDiscarded) {
  Log log({});
  EXPECT_TRUE(log.Enabled(LogLevel::kDebug));
  EXPECT_FALSE(log.Enabled(LogLevel::kTrace));
  log.DiscardPending();
  EXPECT_FALSE(log.Enabled(LogLevel::kDebug));
}

TEST(LogTest, LineBreaksInAMessageAreNeutralized) {
  Log log({});
  log.DiscardPending();
  log.Write(LogLevel::kInfo, L"test", L"a\r\nb\u2028c");
  ASSERT_EQ(log.RecentLines().size(), 1U);
  EXPECT_TRUE(
      log.RecentLines().front().ends_with(L"test - a\xFFFD\xFFFD"
                                          L"b\xFFFD"
                                          L"c"));
}

TEST(LogTest, WarningsAreCountedAndTheListenerRunsForEach) {
  Log log({});
  log.DiscardPending();
  std::atomic<int> calls{0};
  log.SetWarningListener([&calls] { ++calls; });
  log.Write(LogLevel::kInfo, L"test", L"info");
  log.Write(LogLevel::kWarn, L"test", L"warn");
  log.Write(LogLevel::kError, L"test", L"error");
  EXPECT_EQ(log.WarningCount(), 2U);
  EXPECT_EQ(calls.load(), 2);
  log.ResetWarnings();
  EXPECT_EQ(log.WarningCount(), 0U);
  log.SetWarningListener({});
  log.Write(LogLevel::kWarn, L"test", L"warn");
  EXPECT_EQ(log.WarningCount(), 1U);
  EXPECT_EQ(calls.load(), 2);
}

// Child: a qi.exe log with the given -d level writes one line per level.
void WriteEveryLevel(std::optional<LogLevel> debug_level) {
  Log log({.debug_level = debug_level, .to_stderr = true});
  log.DiscardPending();
  for (const LogLevel level :
       {LogLevel::kError, LogLevel::kWarn, LogLevel::kInfo, LogLevel::kDebug, LogLevel::kTrace}) {
    log.Write(level, L"child", std::format(L"level-{}", static_cast<int>(level)));
  }
}

TEST(StderrChild, DISABLED_Default) { WriteEveryLevel(std::nullopt); }
TEST(StderrChild, DISABLED_Debug) { WriteEveryLevel(LogLevel::kDebug); }

TEST(LogTest, StderrTakesWarnByDefaultAndTheDebugLevelOtherwise) {
  const Result<test_support::ChildOutcome> quiet = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"StderrChild", L"Default"), kChildBound);
  ASSERT_TRUE(quiet) << quiet.error().ToString();
  EXPECT_NE(quiet->output.find("ERROR ["), std::string::npos) << quiet->output;
  EXPECT_NE(quiet->output.find("child - level-1"), std::string::npos) << quiet->output;
  EXPECT_EQ(quiet->output.find("child - level-2"), std::string::npos) << quiet->output;

  const Result<test_support::ChildOutcome> debug = test_support::RunThisExecutable(
      test_support::DisabledTestArguments(L"StderrChild", L"Debug"), kChildBound);
  ASSERT_TRUE(debug) << debug.error().ToString();
  EXPECT_NE(debug->output.find("child - level-3"), std::string::npos) << debug->output;
  EXPECT_EQ(debug->output.find("child - level-4"), std::string::npos) << debug->output;
}

}  // namespace
}  // namespace qi::log
