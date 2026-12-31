// The command lines read beside the merge: their answers, their number and a read that throws.

#include "command_line_reads.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/capture/known_process.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::capture::detail {
namespace {

using Reads = std::shared_ptr<CommandLineReads>;

// Reads the test drains; `starts` counts the drains asked for.
[[nodiscard]] Reads Make(CommandLineReads::Read read, int& starts) {
  return std::make_shared<CommandLineReads>(std::move(read),
                                            [&starts](const Reads& /*reads*/) { ++starts; });
}

[[nodiscard]] std::optional<RunningCommandLine> LineOf(std::uint32_t pid) {
  return RunningCommandLine{.create_time = pid, .text = L"mock"};
}

constexpr std::uint32_t kPid = 100;
constexpr std::uint32_t kNext = 104;

TEST(CommandLineReadsTest, EachAskHasItsAnswerFromOneDrain) {
  int starts = 0;
  const Reads reads = Make(LineOf, starts);
  EXPECT_TRUE(reads->Ask(1, kPid));
  EXPECT_TRUE(reads->Ask(2, kNext));
  EXPECT_EQ(starts, 1);
  EXPECT_TRUE(reads->Take().empty());
  reads->Drain({});
  const std::vector<CommandLineReads::Answer> answers = reads->Take();
  ASSERT_EQ(answers.size(), 2U);
  EXPECT_EQ(answers.at(1).ticket, 2U);
  EXPECT_EQ(answers.at(1).line.value_or(RunningCommandLine{}).create_time, kNext);
  EXPECT_TRUE(reads->Take().empty());
  EXPECT_TRUE(reads->Ask(3, kNext));
  EXPECT_EQ(starts, 2);
}

TEST(CommandLineReadsTest, OnePastTheMostIsNotAsked) {
  int starts = 0;
  const Reads reads = Make(LineOf, starts);
  for (std::size_t i = 0; i < CommandLineReads::kMostAsked; ++i) {
    ASSERT_TRUE(reads->Ask(i, kPid));
  }
  EXPECT_FALSE(reads->Ask(CommandLineReads::kMostAsked, kPid));
  reads->Drain({});
  EXPECT_EQ(reads->Take().size(), CommandLineReads::kMostAsked);
  EXPECT_TRUE(reads->Ask(0, kPid));
}

TEST(CommandLineReadsTest, AReadThatThrowsEndsTheDrainAndTheNextAskStartsAnother) {
  int starts = 0;
  const Reads reads = Make(
      [](std::uint32_t pid) {
        if (pid == kPid) {
          throw std::runtime_error("mock");
        }
        return LineOf(pid);
      },
      starts);
  EXPECT_TRUE(reads->Ask(1, kPid));
  EXPECT_THROW(reads->Drain({}), std::runtime_error);
  EXPECT_TRUE(reads->Ask(2, kNext));
  EXPECT_EQ(starts, 2);
  reads->Drain({});
  EXPECT_EQ(reads->Take().size(), 1U);
}

// The end of a capture: an answer that is on its way is waited for, one that never comes is not.
TEST(CommandLineReadsTest, AWaitEndsWithTheLastAnswerOrItsBound) {
  constexpr std::chrono::seconds kLong{30};
  constexpr std::chrono::milliseconds kShort{1};
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  std::latch answers(1);
  const auto reads = std::make_shared<CommandLineReads>(
      [&answers](std::uint32_t pid) {
        answers.wait();
        return LineOf(pid);
      },
      [&workers](const Reads& asked) {
        static_cast<void>(
            workers.Submit(workers::Pool::kIo, L"mock command lines",
                           [asked](const std::stop_token& stop) { asked->Drain(stop); }));
      });
  EXPECT_TRUE(reads->Ask(1, kPid));
  reads->Wait(kShort, {});
  EXPECT_TRUE(reads->Take().empty());
  answers.count_down();
  reads->Wait(kLong, {});
  EXPECT_EQ(reads->Take().size(), 1U);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::capture::detail
