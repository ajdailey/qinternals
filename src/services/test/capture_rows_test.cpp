// CaptureService::Clear and Export: when a clear shows, an export's rows, and one that is canceled.

#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "capture_service_fixture.h"
#include "fake_capture_backend.h"
#include "qi/capture/capture_specs.h"
#include "qi/etw/classic_events.h"
#include "qi/native/etw_calls.h"
#include "qi/services/busy.h"
#include "qi/services/capture_service.h"
#include "qi/services/operation.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "synthetic_events.h"

namespace qi::services {
namespace {

using capture::test::FakeBackend;
using test::kNow;
using test::Outcome;

constexpr std::uint64_t kFileKey = 0xFFFF'8000'0000'2000;
constexpr std::uint64_t kViewBase = 0x10000;
constexpr std::uint64_t kViewSize = 0x1000;
constexpr std::uint64_t kRows = 1500;  // More than one chunk of the exporter's cancel check.
constexpr std::uint64_t kExport = 9;   // An export's generation.

// Holds the export at its first row until Open.
class ExportGate {
 public:
  std::wstring Pass(std::wstring_view path) {
    entered_.store(true);
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return open_; });
    return std::wstring(path);
  }
  void Open() {
    const std::scoped_lock lock(mutex_);
    open_ = true;
    changed_.notify_all();
  }
  [[nodiscard]] bool entered() const noexcept { return entered_.load(); }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool open_ = false;
  std::atomic<bool> entered_{false};
};

class CaptureRowsTest : public test::CaptureServiceFixture {
 public:
  // A started and stopped capture with kRows map events.
  void RecordRows(std::function<std::wstring(std::wstring_view)> path_text = {}) {
    std::unique_ptr<FakeBackend> backend = Backend();
    backend->kernel_source->DeliverAtStop([](native::EtwEventSink& sink) {
      capture::test::EventBuilder built;
      built.Pointer(L"ViewBase", kViewBase)
          .Pointer(L"FileKey", kFileKey)
          .Pointer(L"MiscInfo", 0)
          .Pointer(L"ViewSize", kViewSize)
          .U64(L"ByteOffset", 0)
          .U32(L"ProcessId", capture::test::kMockPid);
      const native::EtwEvent event = built.Classic(etw::kFileIoClass, etw::file_io::kMapFile);
      for (std::uint64_t i = 0; i < kRows; ++i) {
        sink.OnEvent(event);
      }
    });
    Make(std::move(backend), std::move(path_text));
    static_cast<void>(Start());
    ASSERT_TRUE(Done(started_));
    Stop();
    ASSERT_TRUE(Done(stopped_));
    ASSERT_TRUE(stopped_->result.has_value());
    rows_ = stopped_->result->events;
    ASSERT_GT(rows_, 0U);
  }

  std::uint64_t rows_ = 0;
};

TEST_F(CaptureRowsTest, AClearOfARunningCaptureIsPendingUntilAnUpdateShowsIt) {
  const auto held = std::make_shared<std::atomic<bool>>(false);
  Make(Backend(), {}, {.now = [held, test = std::this_thread::get_id()] {
         while (std::this_thread::get_id() != test && held->load()) {
           std::this_thread::yield();
         }
         return kNow;
       }});
  static_cast<void>(Start());
  ASSERT_TRUE(Done(started_));
  held->store(true);
  const CaptureUpdate cleared = service_->Clear();
  held->store(false);
  EXPECT_TRUE(cleared.clearing);
  updates_.clear();
  EXPECT_TRUE(Until([this] { return !updates_.empty() && !updates_.back().second.clearing; }));
  Stop();
  EXPECT_TRUE(Done(stopped_));
}

TEST_F(CaptureRowsTest, AnExportHasTheStoredRowsAndAClearLeavesNone) {
  const test_support::ScopedTempDir folder;
  RecordRows();
  const std::wstring path = (folder.path() / L"mock.csv").wstring();
  const auto exported = std::make_shared<Outcome<ExportedFile>>();
  std::vector<ExportProgress> progress;
  static_cast<void>(service_->Export(
      path, kExport, Enter(Busy::kBusy),
      [&progress, exported](std::uint64_t generation, const ExportProgress& at) {
        EXPECT_EQ(generation, kExport);
        EXPECT_EQ(exported->calls, 0) << "progress after the result";
        progress.push_back(at);
      },
      Into(exported)));
  // The rows are those of the call.
  EXPECT_EQ(service_->Clear().events, 0U);
  ASSERT_TRUE(Done(exported));
  ASSERT_TRUE(exported->result.has_value());
  EXPECT_GE(exported->result->rows, rows_);
  EXPECT_EQ(exported->result->path, path);
  ASSERT_FALSE(progress.empty());
  EXPECT_EQ(progress.back().total, exported->result->rows);
  EXPECT_EQ(FilesIn(folder), 1);

  const auto empty = std::make_shared<Outcome<ExportedFile>>();
  static_cast<void>(service_->Export(
      path, kExport + 1, Enter(Busy::kBusy), [](std::uint64_t, const ExportProgress&) {},
      Into(empty)));
  ASSERT_TRUE(Done(empty));
  ASSERT_TRUE(empty->result.has_value());
  EXPECT_EQ(empty->result->rows, 0U);
}

TEST_F(CaptureRowsTest, ACanceledExportCompletesOnceAndLeavesNoFile) {
  const test_support::ScopedTempDir folder;
  const auto gate = std::make_shared<ExportGate>();
  RecordRows([gate](std::wstring_view path) { return gate->Pass(path); });
  const auto exported = std::make_shared<Outcome<ExportedFile>>();
  Ticket ticket =
      service_->Export((folder.path() / L"mock.csv").wstring(), kExport, Enter(Busy::kBusy),
                       [](std::uint64_t, const ExportProgress&) {}, Into(exported));
  ASSERT_TRUE(Until([&gate] { return gate->entered(); }));
  ticket.Cancel();
  gate->Open();
  ASSERT_TRUE(Done(exported));
  ASSERT_FALSE(exported->result.has_value());
  EXPECT_EQ(exported->result.error().code(), kErrorCancelled);
  EXPECT_EQ(exported->calls, 1);
  EXPECT_EQ(FilesIn(folder), 0);
}

}  // namespace
}  // namespace qi::services
