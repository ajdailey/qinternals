// The lines of qi capture.

#include "qi/cli/capture_output.h"

#include <gtest/gtest.h>

#include <chrono>

#include "capture_texts.h"
#include "qi/controllers/capture_controller.h"
#include "qi/services/capture_service.h"

namespace qi::cli {
namespace {

using namespace std::chrono_literals;

TEST(CaptureOutputTest, EachLineHasItsNumbersInPlace) {
  const CaptureTexts texts = test::MockCaptureTexts();
  const services::CaptureUpdate capture{
      .events = 70,
      .discarded = 9,
      .losses = {.dropped = 1, .unreadable = 2, .events_lost = 4, .buffers_lost = 8},
      .elapsed = 12'900ms};
  EXPECT_EQ(CaptureStarted(0, texts), L"recording");
  EXPECT_EQ(CaptureStarted(30, texts), L"recording 30 s");
  EXPECT_EQ(CaptureProgress(capture, texts), L"at 12 s: 70 events, 7 lost");
  EXPECT_EQ(CaptureCounts(capture, texts), L"70 events in 12 s");
  EXPECT_EQ(CaptureDiscarded(capture, texts), L"9 discarded");
  EXPECT_EQ(CaptureLossLine(capture.losses, texts), L"lost 1, 2, 4, 8 buffers");
  EXPECT_EQ(CaptureWritten(70, L"mock.csv", texts), L"70 rows in mock.csv");
  EXPECT_FALSE(LostAny({}));
  EXPECT_TRUE(LostAny({.buffers_lost = 1}));
}

TEST(CaptureOutputTest, AStartFailureNamesTheRemedyWhereThereIsOne) {
  const CaptureTexts texts = test::MockCaptureTexts();
  EXPECT_EQ(
      CaptureStartFailure({.code = services::kErrorElevationRequired, .text = L"mock"}, L"", texts),
      L"administrator");
  EXPECT_EQ(CaptureStartFailure({.code = services::kErrorDirectoryNotSupported, .text = L"mock"},
                                L"mock.csv", texts),
            L"mock.csv is a folder");
  EXPECT_EQ(CaptureStartFailure({.code = 5, .text = L"StartTraceW: mock"}, L"mock.csv", texts),
            L"no start: StartTraceW: mock");
}

}  // namespace
}  // namespace qi::cli
