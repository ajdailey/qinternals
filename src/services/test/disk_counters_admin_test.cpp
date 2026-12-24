// Admin lane: needs an elevated token. DiskCounting over this system's Kernel-Disk session: an
// unbuffered read of a temporary file counts its bytes for this process; no session of this process
// and no qi-etw-disk thread is left after the last Stop's posted stop, Workers' shutdown or a
// consumer that failed.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#include "counter_source.h"
#include "counting.h"
#include "counting_admin.h"
#include "qi/etw/kernel_disk.h"
#include "qi/native/system_info.h"
#include "qi/services/counters.h"
#include "qi/services/counters_service.h"
#include "qi/services/disk_counters_service.h"
#include "qi/snapshot/process_activity.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/shutdown.h"

namespace qi::services::detail {
namespace {

constexpr CounterSubscriber kProcesses = CounterSubscriber::kProcessList;
constexpr DWORD kChunk = 1U << 20U;
constexpr int kChunks = 16;

class DiskCountersAdminTest : public CountingAdminTest<DiskSessionKind> {
 public:
  DiskCountersAdminTest() : CountingAdminTest(L"disk") {}

  // This process's bytes read in the latest table.
  [[nodiscard]] std::uint64_t BytesRead() const {
    if (!latest_ || !latest_->table) {
      return 0;
    }
    const auto& by_pid = latest_->table->by_pid;
    const auto found = by_pid.find(native::CurrentProcessId());
    return found != by_pid.end() ? found->second.bytes_read : 0;
  }
};

// Writes kChunks chunks to a new file at `path`, onto the disk before it returns.
void WriteFileThrough(const std::filesystem::path& path) {
  const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(file.is_valid()) << GetLastError();
  constexpr std::byte kFill{0x5A};
  const std::vector<std::byte> chunk(kChunk, kFill);
  for (int i = 0; i < kChunks; ++i) {
    DWORD written = 0;
    ASSERT_NE(WriteFile(file.get(), chunk.data(), kChunk, &written, nullptr), FALSE)
        << GetLastError();
    ASSERT_EQ(written, kChunk);
  }
  ASSERT_NE(FlushFileBuffers(file.get()), FALSE) << GetLastError();
}

// Reads the file at `path` past the cache: each read reaches the disk.
void ReadUnbuffered(const std::filesystem::path& path) {
  const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                           OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr));
  ASSERT_TRUE(file.is_valid()) << GetLastError();
  // Page-aligned, as FILE_FLAG_NO_BUFFERING requires of a buffer.
  const wil::unique_virtualalloc_ptr<void> buffer(
      VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  ASSERT_NE(buffer, nullptr);
  for (int i = 0; i < kChunks; ++i) {
    DWORD read = 0;
    ASSERT_NE(ReadFile(file.get(), buffer.get(), kChunk, &read, nullptr), FALSE) << GetLastError();
    ASSERT_EQ(read, kChunk);
  }
}

TEST_F(DiskCountersAdminTest, AnUnbufferedReadCountsItsBytesForThisProcess) {
  constexpr std::uint64_t kAll = std::uint64_t{kChunks} * kChunk;
  const test_support::ScopedTempDir folder;
  const std::filesystem::path path = folder.path() / L"mock.bin";
  ASSERT_NO_FATAL_FAILURE(WriteFileThrough(path));
  DiskCounting counting(workers_, dispatcher_, log_, MakeDiskCounterSource(workers_, log_));
  ASSERT_NO_FATAL_FAILURE(StartCounting(counting, kProcesses));
  const std::uint64_t before = BytesRead();
  ASSERT_NO_FATAL_FAILURE(ReadUnbuffered(path));
  EXPECT_TRUE(DrainUntil([this, before] { return BytesRead() >= before + kAll; }));
  EXPECT_EQ(BytesRead() - before, kAll);
  EXPECT_EQ(latest_.value_or(DiskCounterUpdate{}).events_lost, 0U);
  EXPECT_EQ(log_.Count(L"WARN"), 0U) << "the layout is the one the decoder reads";
}

TEST_F(DiskCountersAdminTest, TheLastStopLeavesNoSessionOnceItsTaskRuns) {
  DiskCounting counting(workers_, dispatcher_, log_, MakeDiskCounterSource(workers_, log_));
  ASSERT_NO_FATAL_FAILURE(StartCounting(counting, kProcesses));
  EXPECT_EQ(SessionsListed(), 1U);
  counting.Stop(kProcesses);
  static_cast<void>(dispatcher_.Drain());
  EXPECT_TRUE(SessionGone());
  EXPECT_TRUE(ConsumerThreadGone());
}

TEST_F(DiskCountersAdminTest, TheShutdownLeavesNoSessionAndNoConsumerThread) {
  DiskCounting counting(workers_, dispatcher_, log_, MakeDiskCounterSource(workers_, log_));
  ASSERT_NO_FATAL_FAILURE(StartCounting(counting, kProcesses));
  workers_.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_FALSE(SessionListed());
  EXPECT_TRUE(test_support::QiThreadsAfter(kAdminBound).empty());
}

TEST_F(DiskCountersAdminTest, AFailedConsumerLeavesNoSession) {
  DiskCounting counting(workers_, dispatcher_, log_,
                        std::make_unique<FailingConsumerSource<etw::DiskEvent>>(
                            MakeDiskCounterSource(workers_, log_)));
  Count(counting, kProcesses);
  ASSERT_TRUE(DrainUntil([this] { return Is(CounterStatus::kUnavailable); }));
  EXPECT_TRUE(SessionGone());
  EXPECT_EQ(log_.Count(L"disk counters unavailable"), 1U);
}

}  // namespace
}  // namespace qi::services::detail
