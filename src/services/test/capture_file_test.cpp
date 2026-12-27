// The file made at the start of a recording fails at the export: the rows go to a new one. Each
// step of a file that can fail does, for both formats.

#include "capture_file.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "capture_service_fixture.h"
#include "fake_capture_backend.h"
#include "mock_capture.h"
#include "qi/capture/capture_specs.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/capture/record_channel.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/native/replacing_file.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "synthetic_events.h"

namespace qi::services {
namespace {

using capture::test::FakeBackend;
using native::ReplacingStep;
using test::Outcome;

constexpr std::uint32_t kErrorBadHandle = 6;     // ERROR_INVALID_HANDLE
constexpr std::uint32_t kErrorWriteFault = 29;   // ERROR_WRITE_FAULT
constexpr std::uint32_t kErrorNetnameGone = 64;  // ERROR_NETNAME_DELETED
constexpr std::uint32_t kErrorFullDisk = 112;    // ERROR_DISK_FULL
constexpr std::uint32_t kErrorQuota = 1295;      // ERROR_DISK_QUOTA_EXCEEDED
constexpr std::uint64_t kRows = 1500;
// Room for all of them at once.
constexpr capture::ChannelLimits kRoomForRows{
    .records = 2048, .bytes = std::size_t{1} << 18, .max_record_bytes = 1024};
constexpr std::size_t kLongPath = 1000;  // So that a CSV file of the rows takes several writes.

// Which calls of the files made fail, in the order the files are made.
struct Failing {
  ReplacingStep step = ReplacingStep::kWrite;
  int from = 1;    // The first call of that step that fails; every later one does too,
  int until = -1;  // up to this one, counted over all files; -1: to the last.
  std::uint32_t error = kErrorNetnameGone;
};

class CaptureFileTest : public test::CaptureServiceFixture {
 public:
  // A stopped recording of kRows rows whose file, `name`, was made at the start.
  // Each row's path has `path_length` characters in a CSV file.
  void Record(const std::wstring& name, std::function<std::uint32_t(ReplacingStep)> file_step) {
    std::unique_ptr<FakeBackend> backend = Backend();
    backend->kernel_source->DeliverAtStop([](native::EtwEventSink& sink) {
      constexpr std::uint64_t kAddress = 0x10000;
      capture::test::EventBuilder built;
      built.Pointer(L"ViewBase", kAddress)
          .Pointer(L"FileKey", kAddress)
          .Pointer(L"MiscInfo", 0)
          .Pointer(L"ViewSize", kAddress)
          .U64(L"ByteOffset", 0)
          .U32(L"ProcessId", capture::test::kMockPid);
      const native::EtwEvent event = built.Classic(etw::kFileIoClass, etw::file_io::kMapFile);
      for (std::uint64_t i = 0; i < kRows; ++i) {
        sink.OnEvent(event);
      }
    });
    capture::CaptureOptions options = capture::test::SmallOptions();
    options.kernel_channel = kRoomForRows;
    Make(std::move(backend),
         [](std::wstring_view /*nt_path*/) { return std::wstring(kLongPath, L'x'); },
         {.file_step = std::move(file_step), .options = options});
    path_ = (folder_.path() / name).wstring();
    static_cast<void>(Start({.file = path_}));
    ASSERT_TRUE(Done(started_));
    ASSERT_TRUE(started_->result.has_value()) << started_->result.error().ToString();
    Stop();
    ASSERT_TRUE(Done(stopped_));
    ASSERT_TRUE(stopped_->result.has_value());
    ASSERT_GE(stopped_->result->events, kRows);
  }
  [[nodiscard]] std::shared_ptr<Outcome<ExportedFile>> Export() {
    const auto exported = std::make_shared<Outcome<ExportedFile>>();
    static_cast<void>(service_->Export(
        path_, ++generation_, Enter(Busy::kBusy), [](std::uint64_t, const ExportProgress&) {},
        Into(exported)));
    EXPECT_TRUE(Done(exported));
    return exported;
  }

  test_support::ScopedTempDir folder_;
  std::wstring path_;
};

// A hook that fails the calls of `failing`.
[[nodiscard]] std::function<std::uint32_t(ReplacingStep)> Fail(const Failing& failing) {
  return [failing, calls = std::make_shared<std::atomic<int>>(0)](ReplacingStep step) {
    if (step != failing.step) {
      return std::uint32_t{0};
    }
    const int call = ++*calls;
    return call >= failing.from && (failing.until < 0 || call <= failing.until) ? failing.error
                                                                                : std::uint32_t{0};
  };
}

// The first write, one in the middle, and the rename of the file made at the start.
TEST_F(CaptureFileTest, ARecordingWhoseFileFailsIsWrittenToANewOne) {
  constexpr std::array kFailing{
      Failing{.step = ReplacingStep::kWrite, .from = 1, .until = 1},
      Failing{.step = ReplacingStep::kWrite, .from = 2, .until = 2, .error = kErrorBadHandle},
      Failing{.step = ReplacingStep::kRename, .from = 1, .until = 1}};
  for (const wchar_t* name : {L"mock.csv", L"mock.qic"}) {
    for (const Failing& failing : kFailing) {
      SCOPED_TRACE(testing::Message() << name << " call " << failing.from << " of step "
                                      << static_cast<int>(failing.step));
      ASSERT_NO_FATAL_FAILURE(Record(name, Fail(failing)));
      const std::shared_ptr<Outcome<ExportedFile>> exported = Export();
      ASSERT_TRUE(exported->result.has_value()) << exported->result.error().ToString();
      EXPECT_GE(exported->result->rows, kRows);
      EXPECT_EQ(exported->result->path, path_) << "the name asked for";
      EXPECT_FALSE(exported->result->held);
      EXPECT_EQ(FilesIn(folder_), 1) << "no temporary file of the first";
      if (path_.ends_with(L".qic")) {
        const Result<capture::LoadedCapture> read = capture::QicReader().Load(path_, {});
        ASSERT_TRUE(read.has_value()) << read.error().ToString();
        EXPECT_EQ(read->rows.end() - read->rows.first(), exported->result->rows);
      } else {
        EXPECT_GT(std::filesystem::file_size(path_), kRows * kLongPath);
      }
      service_.reset();
      std::filesystem::remove(path_);
    }
  }
}

TEST_F(CaptureFileTest, WhenTheNewFileFailsTooTheErrorNamesBoth) {
  int calls = 0;
  ASSERT_NO_FATAL_FAILURE(Record(L"mock.csv", [&calls](ReplacingStep /*step*/) {
    return ++calls == 1 ? kErrorNetnameGone : kErrorBadHandle;
  }));
  const std::shared_ptr<Outcome<ExportedFile>> exported = Export();
  ASSERT_FALSE(exported->result.has_value());
  EXPECT_EQ(exported->result.error().code(), kErrorWriteFault);
  const std::wstring text = exported->result.error().ToString();
  EXPECT_TRUE(text.contains(L"Win32 error 64 ")) << text;
  EXPECT_TRUE(text.contains(L"Win32 error 6 ")) << text;
  EXPECT_EQ(calls, 2) << "one new file, no more";
  EXPECT_EQ(FilesIn(folder_), 0);
}

// A new file would find the disk as full.
TEST_F(CaptureFileTest, AFullDiskOrAUsedUpQuotaIsNotTriedAgain) {
  for (const std::uint32_t error : {kErrorFullDisk, kErrorQuota}) {
    SCOPED_TRACE(error);
    int calls = 0;
    ASSERT_NO_FATAL_FAILURE(Record(L"mock.csv", [&calls, error](ReplacingStep /*step*/) {
      ++calls;
      return error;
    }));
    const std::shared_ptr<Outcome<ExportedFile>> exported = Export();
    ASSERT_FALSE(exported->result.has_value());
    EXPECT_EQ(exported->result.error().code(), error);
    EXPECT_EQ(calls, 1);
    service_.reset();
  }
}

// The clock of these facts fits no capture file, so the writer fails before it writes a byte.
TEST_F(CaptureFileTest, AnErrorOfTheRowsIsNotTriedAgain) {
  constexpr std::uint32_t kErrorInvalidData = 13;
  const std::wstring path = (folder_.path() / L"mock.qic").wstring();
  test_support::RecordingLogSink log;
  const native::ReplacingOptions options{.log = &log};
  Result<native::ReplacingFile> reserved = native::ReplacingFile::Create(path, options);
  ASSERT_TRUE(reserved.has_value());
  const Result<ExportedFile> saved =
      detail::SaveCapture({.facts = {.clock = {.frequency = 0}}, .loaded = true}, path,
                          *std::move(reserved), options, {}, [](std::uint64_t, std::uint64_t) {});
  ASSERT_FALSE(saved.has_value());
  EXPECT_EQ(saved.error().code(), kErrorInvalidData);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(FilesIn(folder_), 0);
}

// Rows with paths of 2,000,000 characters for a disk without free space. A loaded capture's file is
// not begun, once; a recording's is written until the disk says it is full.
TEST_F(CaptureFileTest, OnlyALoadedCapturesCsvFileIsRefusedForWantOfSpace) {
  constexpr std::size_t kHugePath = 2'000'000;
  constexpr std::uint32_t kMockRows = 3000;
  constexpr std::uint64_t kVolume = std::uint64_t{1} << 40;
  capture::EventStore store(capture::test::SmallSegments());
  capture::test::MockRows().Append(store, 0, kMockRows);
  for (const bool loaded : {true, false}) {
    SCOPED_TRACE(loaded);
    int calls = 0;
    int asked = 0;
    const native::ReplacingOptions options{.before_step =
                                               [&calls](ReplacingStep /*step*/) {
                                                 ++calls;
                                                 return kErrorFullDisk;
                                               },
                                           .space =
                                               [&asked] {
                                                 ++asked;
                                                 return native::VolumeSpace{.free = 0,
                                                                            .total = kVolume};
                                               }};
    const std::wstring path = (folder_.path() / L"mock.csv").wstring();
    Result<native::ReplacingFile> reserved = native::ReplacingFile::Create(path, options);
    ASSERT_TRUE(reserved.has_value());
    const Result<ExportedFile> saved = detail::SaveCapture(
        {.rows = store.View(),
         .facts = capture::test::MockFacts(),
         .path_text = [](std::wstring_view) { return std::wstring(kHugePath, L'x'); },
         .loaded = loaded},
        path, *std::move(reserved), options, {}, [](std::uint64_t, std::uint64_t) {});
    ASSERT_FALSE(saved.has_value());
    EXPECT_EQ(saved.error().code(), loaded ? kErrorFileTooLarge : kErrorFullDisk)
        << saved.error().ToString();
    EXPECT_EQ(calls, loaded ? 0 : 1);
    EXPECT_EQ(asked, loaded ? 1 : 0);
    EXPECT_EQ(FilesIn(folder_), 0);
  }
}

}  // namespace
}  // namespace qi::services
