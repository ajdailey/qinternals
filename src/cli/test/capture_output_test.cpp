// The lines of qi capture.

#include "qi/cli/capture_output.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "capture_texts.h"
#include "qi/controllers/capture_controller.h"
#include "qi/services/capture_service.h"

namespace qi::cli {
namespace {

using namespace std::chrono_literals;

constexpr std::uint32_t kErrorPathNotFound = 3;
constexpr std::uint32_t kErrorAccessDenied = 5;
constexpr std::uint32_t kErrorHandleDiskFull = 39;
constexpr std::uint32_t kErrorDiskFull = 112;
constexpr std::uint32_t kErrorInvalidName = 123;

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
  EXPECT_EQ(CaptureLossLine(capture.losses, texts), L"lost: 1 dropped, 2 unreadable, 4 by Windows");
  EXPECT_EQ(CaptureWritten(70, L"mock.csv", texts), L"70 rows in mock.csv");
  EXPECT_FALSE(LostAny({}));
  EXPECT_TRUE(LostAny({.buffers_lost = 1}));
}

TEST(CaptureOutputTest, OneHasItsOwnForm) {
  const CaptureTexts texts = test::MockCaptureTexts();
  const services::CaptureUpdate capture{.events = 1, .discarded = 1, .elapsed = 1s};
  EXPECT_EQ(CaptureStarted(1, texts), L"recording a second");
  EXPECT_EQ(CaptureProgress(capture, texts), L"at 1 s: an event, 0 lost");
  EXPECT_EQ(CaptureCounts(capture, texts), L"an event in 1 s");
  EXPECT_EQ(CaptureDiscarded(capture, texts), L"one discarded");
  EXPECT_EQ(CaptureWritten(1, L"mock.csv", texts), L"a row in mock.csv");
}

TEST(CaptureOutputTest, TheLossLineHasOnlyTheReasonsThatApply) {
  const CaptureTexts texts = test::MockCaptureTexts();
  EXPECT_EQ(CaptureLossLine({.dropped = 3}, texts), L"lost: 3 dropped");
  EXPECT_EQ(CaptureLossLine({.unreadable = 3}, texts), L"lost: 3 unreadable");
  EXPECT_EQ(CaptureLossLine({.dropped = 1, .events_lost = 3}, texts),
            L"lost: 1 dropped, 3 by Windows");
  EXPECT_EQ(CaptureLossLine({.buffers_lost = 3}, texts), L"lost: some by Windows");
}

TEST(CaptureOutputTest, AStartFailureNamesTheRemedyWhereThereIsOne) {
  const CaptureTexts texts = test::MockCaptureTexts();
  const auto line = [&texts](std::uint32_t code, bool file_refused) {
    return CaptureStartFailure({.code = code, .text = L"mock call"}, file_refused, L"mock.csv",
                               texts);
  };
  EXPECT_EQ(line(services::kErrorElevationRequired, false), L"administrator");
  EXPECT_EQ(line(services::kErrorDirectoryNotSupported, true), L"mock.csv is a folder");
  EXPECT_EQ(line(kErrorAccessDenied, true), L"no start for mock.csv: denied 5");
  EXPECT_EQ(line(kErrorAccessDenied, false), L"no start: mock call") << "a session's";
  EXPECT_EQ(line(kErrorInvalidName, true), L"no start: mock call");
}

TEST(CaptureOutputTest, AFileThatIsNotWrittenHasItsProblemOrTheFailedCall) {
  const CaptureTexts texts = test::MockCaptureTexts();
  const auto line = [&texts](std::uint32_t code) {
    return CaptureExportFailure({.code = code, .text = L"mock call"}, L"mock.csv", texts);
  };
  EXPECT_EQ(line(services::kErrorDirectoryNotSupported), L"mock.csv is a folder");
  EXPECT_EQ(line(kErrorPathNotFound), L"mock.csv failed: no folder 3");
  EXPECT_EQ(line(services::kErrorFileReadOnly), L"mock.csv failed: read-only 6009");
  EXPECT_EQ(line(services::kErrorSharingViolation), L"mock.csv failed: open 32");
  EXPECT_EQ(line(kErrorAccessDenied), L"mock.csv failed: denied 5");
  EXPECT_EQ(line(kErrorHandleDiskFull), L"mock.csv failed: full 39");
  EXPECT_EQ(line(kErrorDiskFull), L"mock.csv failed: full 112");
  EXPECT_EQ(line(services::kErrorFileTooLarge), L"mock.csv failed: no space: mock call");
  EXPECT_EQ(line(kErrorInvalidName), L"mock.csv failed: mock call");
}

TEST(CaptureOutputTest, AFileThatIsNotReadHasItsProblemOrTheFailedCall) {
  const CaptureTexts texts = test::MockCaptureTexts();
  const auto line = [&texts](std::uint32_t code) {
    return CaptureLoadFailure({.code = code, .text = L"mock call"}, L"mock.qic", texts);
  };
  constexpr std::uint32_t kErrorFileNotFound = 2;
  EXPECT_EQ(line(services::kErrorBadFormat), L"mock.qic unread: no capture 11");
  EXPECT_EQ(line(services::kErrorUnknownRevision), L"mock.qic unread: other version 1305");
  EXPECT_EQ(line(services::kErrorFileCorrupt), L"mock.qic unread: damaged 1392");
  EXPECT_EQ(line(services::kErrorFileTooLarge), L"mock.qic unread: large 223");
  EXPECT_EQ(line(services::kErrorOutOfMemory), L"mock.qic unread: memory 14");
  EXPECT_EQ(line(kErrorFileNotFound), L"mock.qic unread: no file 2");
  EXPECT_EQ(line(kErrorPathNotFound), L"mock.qic unread: no file 3");
  EXPECT_EQ(line(services::kErrorSharingViolation), L"mock.qic unread: load open 32");
  EXPECT_EQ(line(kErrorAccessDenied), L"mock.qic unread: load denied 5");
  EXPECT_EQ(line(kErrorInvalidName), L"mock.qic unread: mock call");
}

}  // namespace
}  // namespace qi::cli
