// LossWarnings: one WARN per reason per capture, the first time its count is above 0, whatever
// the count does after; a new reporter (a new capture) warns again.

#include "qi/capture/losses.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qi/test_support/recording_log_sink.h"

namespace qi::capture {
namespace {

constexpr std::uint64_t kFewDropped = 5;
constexpr std::uint64_t kManyDropped = 500;

TEST(LossWarningsTest, EachReasonWarnsOncePerCapture) {
  test_support::RecordingLogSink log;
  LossWarnings warnings;
  warnings.Report(LossCounts{}, LossTexts{}, log);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  LossCounts counts;
  counts.dropped = kFewDropped;
  counts.gaps = 1;
  warnings.Report(counts, LossTexts{}, log);
  EXPECT_EQ(log.Count(L"WARN"), 1U);
  counts.dropped = kManyDropped;
  counts.decode_failed = 1;
  warnings.Report(counts, LossTexts{.decode_failed = L"mock decode failure", .decoder_threw = {}},
                  log);
  EXPECT_EQ(log.Count(L"WARN"), 2U);
  EXPECT_EQ(log.Count(L"mock decode failure"), 1U);
  counts.oversized = 1;
  counts.decoder_threw = 1;
  counts.events_lost = 1;
  for (int i = 0; i < 3; ++i) {
    warnings.Report(counts, LossTexts{}, log);
  }
  EXPECT_EQ(log.Count(L"WARN"), 5U);

  LossWarnings next_capture;
  next_capture.Report(counts, LossTexts{}, log);
  EXPECT_EQ(log.Count(L"WARN"), 10U);
}

TEST(LossCountsTest, OnlyADroppedRecordHasAMarker) {
  EXPECT_FALSE(LostWithoutMarker({.dropped = 1, .gaps = 1}));
  for (const LossCounts& lost :
       {LossCounts{.decode_failed = 1}, LossCounts{.oversized = 1}, LossCounts{.decoder_threw = 1},
        LossCounts{.events_lost = 1}, LossCounts{.buffers_lost = 1}}) {
    EXPECT_TRUE(LostWithoutMarker(lost));
  }
}

}  // namespace
}  // namespace qi::capture
