// CaptureService::Load and the capture files Export writes: the state and the rows of a loaded
// capture, what a failure keeps, and what a clear and a start leave.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "capture_file.h"
#include "capture_service_fixture.h"
#include "fake_capture_backend.h"
#include "mock_capture.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/csv_exporter.h"
#include "qi/capture/event_store.h"
#include "qi/capture/qic_reader.h"
#include "qi/capture/qic_writer.h"
#include "qi/common/error.h"
#include "qi/common/version.h"
#include "qi/native/files.h"
#include "qi/native/replacing_file.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::services {
namespace {

using test::Outcome;

constexpr std::uint64_t kLoad = 21;
constexpr std::uint32_t kErrorFileNotFound = 2;
constexpr std::uint32_t kRows = 3000;
constexpr std::uint64_t kMostBytes = std::uint64_t{64} << 20;

class CaptureLoadTest : public test::CaptureServiceFixture {
 public:
  void SetUp() override {
    test::CaptureServiceFixture::SetUp();
    capture::EventStore store(capture::test::SmallSegments());
    capture::test::MockRows().Append(store, 0, kRows);
    stored_ = store.Stored();
    const auto names = [](std::wstring_view) {
      return capture::PathNames{.drives = {{.letter = L'Q', .device = L"\\Device\\Mock1"}}};
    };
    ASSERT_TRUE(capture::QicWriter(capture::test::MockFacts(), names)
                    .Write(store.View(), file_, {}, [](std::uint64_t, std::uint64_t) {})
                    .has_value());
  }

  [[nodiscard]] std::shared_ptr<Outcome<CaptureUpdate>> Load(const std::wstring& path,
                                                             const std::wstring& output = {}) {
    const auto loaded = std::make_shared<Outcome<CaptureUpdate>>();
    static_cast<void>(
        service_->Load({.file = path, .output = output}, kLoad, Enter(Busy::kBusy), Into(loaded)));
    EXPECT_TRUE(Done(loaded));
    EXPECT_EQ(loaded->generation, kLoad);
    return loaded;
  }
  [[nodiscard]] std::shared_ptr<Outcome<ExportedFile>> Export(const std::wstring& path) {
    const auto exported = std::make_shared<Outcome<ExportedFile>>();
    static_cast<void>(service_->Export(
        path, kLoad, Enter(Busy::kBusy), [](std::uint64_t, const ExportProgress&) {},
        Into(exported)));
    EXPECT_TRUE(Done(exported));
    return exported;
  }
  [[nodiscard]] std::wstring InFolder(const wchar_t* name) const {
    return (folder_.path() / name).wstring();
  }
  [[nodiscard]] static std::vector<std::byte> Read(const std::wstring& path) {
    return native::ReadFileCapped(path, kMostBytes).value_or(std::vector<std::byte>());
  }

  test_support::ScopedTempDir folder_;
  std::wstring file_ = InFolder(L"mock.qic");
  std::uint64_t stored_ = 0;
};

TEST_F(CaptureLoadTest, ALoadedCaptureShowsWhatItsRecordingLeftAndStartsNothing) {
  std::unique_ptr<capture::test::FakeBackend> backend = Backend();
  Make(std::move(backend));
  const auto loaded = Load(file_);
  ASSERT_TRUE(loaded->result.has_value()) << loaded->result.error().ToString();
  const capture::CaptureFacts facts = capture::test::MockFacts();
  const CaptureUpdate want{
      .status = CaptureStatus::kStopped,
      .events = stored_,
      .losses = {.dropped = facts.losses.dropped,
                 .unreadable = facts.losses.decode_failed + facts.losses.oversized +
                               facts.losses.decoder_threw,
                 .events_lost = facts.losses.events_lost,
                 .buffers_lost = facts.losses.buffers_lost},
      .elapsed = std::chrono::milliseconds(facts.elapsed_ms),
      .costly = CostlyRows::kUnavailable,
      .costly_reason = facts.filter_reason,
      .reason = facts.reason,
      .ended = true,
      .complete = false};
  EXPECT_EQ(*loaded->result, want);
  EXPECT_EQ(service_->Current(), want);
  EXPECT_TRUE(updates_.empty());
}

// The names are those of the PC that captured, not of this one.
TEST_F(CaptureLoadTest, AnExportOfALoadedCaptureHasTheFilesNamesZoneAndRows) {
  Make(Backend(), [](std::wstring_view) { return std::wstring(L"of this PC"); });
  ASSERT_TRUE(Load(file_)->result.has_value());
  const std::wstring csv = InFolder(L"mock.csv");
  const auto exported = Export(csv);
  ASSERT_TRUE(exported->result.has_value());
  EXPECT_EQ(exported->result->rows, kRows);
  const Result<capture::LoadedCapture> loaded = capture::QicReader().Load(file_, {});
  ASSERT_TRUE(loaded.has_value());
  capture::CsvFormat format = capture::test::FormatOf(loaded->facts);
  format.path_text = detail::PathTextOf(loaded->names);
  const std::string want = capture::test::CsvOf(loaded->rows, format);
  EXPECT_NE(want.find("Q:\\folder"), std::string::npos);
  EXPECT_NE(want.find("Time (UTC-09:30)"), std::string::npos);
  std::string text;
  for (const std::byte byte : Read(csv)) {
    text.push_back(static_cast<char>(byte));
  }
  EXPECT_TRUE(text == want);

  // Saved again it is the same capture, whose writer is this version.
  const std::wstring again = InFolder(L"again.QIC");
  ASSERT_TRUE(Export(again)->result.has_value());
  const Result<capture::LoadedCapture> copy = capture::QicReader().Load(again, {});
  ASSERT_TRUE(copy.has_value()) << copy.error().ToString();
  EXPECT_EQ(copy->facts.writer, kVersionParts);
  EXPECT_EQ(copy->facts.offset_minutes, loaded->facts.offset_minutes);
  EXPECT_EQ(copy->facts.windows.build, loaded->facts.windows.build);
  EXPECT_EQ(copy->names, loaded->names);
  EXPECT_TRUE(capture::test::CsvOf(copy->rows, format) == want);
}

// The service asks for the volume's space for a CSV file of a loaded capture, not of a recording.
TEST_F(CaptureLoadTest, OnlyALoadedCapturesCsvFileAsksForTheSpace) {
  constexpr std::uint64_t kVolume = std::uint64_t{1} << 40;
  const auto asked = std::make_shared<std::atomic<int>>(0);
  Make(Backend(), {}, {.file_space = [asked] {
         ++*asked;
         return native::VolumeSpace{.free = kVolume, .total = kVolume};
       }});
  ASSERT_TRUE(Load(file_)->result.has_value());
  EXPECT_TRUE(Export(InFolder(L"loaded.csv"))->result.has_value());
  const int loaded = asked->load();
  EXPECT_GT(loaded, 0);
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  EXPECT_TRUE(Export(InFolder(L"recorded.csv"))->result.has_value());
  EXPECT_EQ(asked->load(), loaded);
}

TEST_F(CaptureLoadTest, AFailedAndACanceledLoadKeepTheLastCapture) {
  Make(Backend());
  ASSERT_TRUE(Load(file_)->result.has_value());
  const CaptureUpdate before = service_->Current();
  const auto missing = Load(InFolder(L"none.qic"));
  ASSERT_FALSE(missing->result.has_value());
  EXPECT_EQ(missing->result.error().code(), kErrorFileNotFound);
  std::vector<std::byte> damaged = Read(file_);
  damaged.at(damaged.size() / 2) ^= std::byte{1};
  const std::wstring bad = InFolder(L"bad.qic");
  ASSERT_TRUE(native::WriteFileReplacing(bad, damaged).has_value());
  const auto corrupt = Load(bad);
  ASSERT_FALSE(corrupt->result.has_value());
  EXPECT_EQ(corrupt->result.error().code(), kErrorFileCorrupt);
  EXPECT_EQ(service_->Current(), before);

  const auto canceled = std::make_shared<Outcome<CaptureUpdate>>();
  Ticket ticket = service_->Load({.file = file_}, kLoad, Enter(Busy::kBusy), Into(canceled));
  ticket.Cancel();
  ASSERT_TRUE(Done(canceled));
  // The load can win.
  EXPECT_TRUE(canceled->result.has_value() || canceled->result.error().code() == kErrorCancelled);
  EXPECT_EQ(service_->Current(), before);
}

// As a recording: before the file is read, so also before what is wrong with it is told.
TEST_F(CaptureLoadTest, AnOutputThatCannotBeWrittenEndsTheLoadFirst) {
  Make(Backend());
  ASSERT_TRUE(Load(file_)->result.has_value());
  EXPECT_FALSE(service_->Current().file_refused);
  const CaptureUpdate before = service_->Current();
  const auto refused = Load(InFolder(L"none.qic"), folder_.path().wstring());
  ASSERT_FALSE(refused->result.has_value());
  EXPECT_EQ(refused->result.error().code(), kErrorDirectoryNotSupported);
  CaptureUpdate want = before;
  want.file_refused = true;
  EXPECT_EQ(service_->Current(), want);
  EXPECT_FALSE(Load(InFolder(L"none.qic"), InFolder(L"mock.csv"))->result.has_value());
  EXPECT_FALSE(service_->Current().file_refused) << "it is the file to read that is missing";
  EXPECT_EQ(FilesIn(folder_), 1) << "a load that failed leaves no new file";
}

TEST_F(CaptureLoadTest, AClearLeavesALoadedCaptureWithoutRows) {
  Make(Backend());
  ASSERT_TRUE(Load(file_)->result.has_value());
  const CaptureUpdate cleared = service_->Clear();
  EXPECT_EQ(cleared.events, 0U);
  EXPECT_EQ(cleared.discarded, 0U);
  EXPECT_FALSE(cleared.clearing);
  EXPECT_FALSE(cleared.complete);
  const auto exported = Export(InFolder(L"mock.csv"));
  ASSERT_TRUE(exported->result.has_value());
  EXPECT_EQ(exported->result->rows, 0U);
}

TEST_F(CaptureLoadTest, ARecordingTakesTheLoadedCapturesPlaceAndALoadTheRecordings) {
  Make(Backend());
  ASSERT_TRUE(Load(file_)->result.has_value());
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(started_->result.has_value()) << started_->result.error().ToString();
  EXPECT_EQ(started_->result->status, CaptureStatus::kRunning);
  EXPECT_TRUE(started_->result->reason.empty());
  Stop();
  ASSERT_TRUE(Done(stopped_));
  EXPECT_LT(service_->Current().events, stored_);
  EXPECT_TRUE(service_->Current().complete);
  ASSERT_TRUE(Load(file_)->result.has_value());
  EXPECT_EQ(service_->Current().events, stored_);
}

// Through the file, its end is told as it was after the recording's own stop.
TEST_F(CaptureLoadTest, ARecordingThatEndedByItselfIsLoadedAsOneThatDid) {
  std::unique_ptr<capture::test::FakeBackend> backend = Backend();
  const auto source = backend->manifest_source;
  Make(std::move(backend));
  for (const bool ends : {true, false}) {
    static_cast<void>(Start());
    ASSERT_TRUE(Done(started_));
    if (ends) {
      source->End(Error::Win32(capture::test::kErrorBadLength, L"ProcessTrace"));
      ASSERT_TRUE(Until([this] { return service_->Current().status == CaptureStatus::kEnded; }));
      EXPECT_TRUE(service_->Current().ended);
    }
    Stop();
    ASSERT_TRUE(Done(stopped_));
    const CaptureUpdate recorded = service_->Current();
    EXPECT_EQ(recorded.ended, ends);
    EXPECT_EQ(recorded.reason.empty(), !ends);
    const std::wstring path = InFolder(L"ended.qic");
    ASSERT_TRUE(Export(path)->result.has_value());
    const auto loaded = Load(path);
    ASSERT_TRUE(loaded->result.has_value()) << loaded->result.error().ToString();
    EXPECT_EQ(loaded->result->ended, recorded.ended);
    EXPECT_EQ(loaded->result->complete, recorded.complete);
    EXPECT_EQ(loaded->result->reason, recorded.reason);
  }
}

// The merge of the last recording outlives its stop: a start is refused before it has replaced the
// rows, which keep their own options and time.
TEST_F(CaptureLoadTest, AStartRefusedBesideTheLastRowsKeepsWhatTheyAreFrom) {
  const auto hold = std::make_shared<std::atomic<bool>>(false);
  const auto held = std::make_shared<std::atomic<bool>>(false);
  Make(Backend(), {}, {.now = [hold, held, test = std::this_thread::get_id()] {
         while (hold->load() && std::this_thread::get_id() != test) {
           held->store(true);
           std::this_thread::yield();
         }
         return test::kNow;
       }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  ASSERT_TRUE(Until([this] { return service_->Current().elapsed > std::chrono::milliseconds(0); }));
  hold->store(true);
  ASSERT_TRUE(Until([&held] { return held->load(); }));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  const CaptureUpdate before = service_->Current();
  static_cast<void>(Start({.stacks = false}));
  EXPECT_TRUE(Done(started_));
  const CaptureUpdate after = service_->Current();
  const std::wstring path = InFolder(L"own.qic");
  const auto exported = Export(path);
  hold->store(false);
  ASSERT_FALSE(started_->result.has_value());
  EXPECT_EQ(started_->result.error().code(), capture::test::kErrorInvalidState);
  EXPECT_EQ(after, before);
  ASSERT_TRUE(exported->result.has_value());
  const Result<capture::LoadedCapture> own = capture::QicReader().Load(path, {});
  ASSERT_TRUE(own.has_value()) << own.error().ToString();
  EXPECT_TRUE(own->facts.stacks);
  EXPECT_EQ(std::chrono::milliseconds(own->facts.elapsed_ms), before.elapsed);
}

// A recording saved to a capture file tells what this PC and this run are.
TEST_F(CaptureLoadTest, ARecordingsFileHasItsFactsAndNames) {
  Make(Backend());
  static_cast<void>(Start({.stacks = false}));
  ASSERT_TRUE(Done(started_));
  Stop();
  ASSERT_TRUE(Done(stopped_));
  const std::wstring path = InFolder(L"own.qic");
  const auto exported = Export(path);
  ASSERT_TRUE(exported->result.has_value()) << exported->result.error().ToString();
  const Result<capture::LoadedCapture> own = capture::QicReader().Load(path, {});
  ASSERT_TRUE(own.has_value()) << own.error().ToString();
  const capture::CaptureOptions options = capture::test::SmallOptions();
  EXPECT_FALSE(own->facts.stacks);
  EXPECT_EQ(own->facts.filter, capture::FilterOperations::kOff);
  EXPECT_EQ(own->facts.clock.counter, test::kNow);
  EXPECT_EQ(own->facts.writer, kVersionParts);
  EXPECT_NE(own->facts.windows.build, 0U);
  EXPECT_NE(own->facts.architecture, capture::CaptureArchitecture::kOther);
  EXPECT_EQ(own->facts.buffer_kib, options.buffer_kib);
  EXPECT_EQ(own->facts.maximum_buffers, options.maximum_buffers);
  EXPECT_EQ(own->rows.end() - own->rows.first(), exported->result->rows);
}

}  // namespace
}  // namespace qi::services
