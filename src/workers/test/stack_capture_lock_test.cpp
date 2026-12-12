// native::MakeStackCapture's capture against a thread holding the process heap lock or the loader
// lock, and thread start while the loader lock is held. Each holder lets go after kHold, and the
// capture runs on a helper thread the test waits on with a bound, below the hang watchdog's limit,
// so a capture that blocks ends as a test failure, not a hang. Under src/workers because the
// holders are threads of their own.

#include <crtdbg.h>
#include <gtest/gtest.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

#include "loader_lock_fixture.h"
#include "qi/common/expected.h"
#include "qi/native/stack_capture.h"
#include "qi/native/threads.h"
#include "qi/test_support/emulation.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "test_util.h"

namespace qi::workers {
namespace {

using test_util::LockHold;

constexpr std::chrono::milliseconds kHold{10000};
// Past the hold, so work that waited on the lock outside a suspend window ends first.
constexpr std::chrono::milliseconds kWorkBound{15000};
constexpr DWORD kResumeFailed = static_cast<DWORD>(-1);
constexpr std::chrono::milliseconds kSubmitBound{1000};

// The CRT debug allocation hook exists in Debug builds; under ASan allocations bypass it.
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
constexpr bool kCountsAllocations = true;

// CRT allocations (malloc, and operator new through it) made on one thread, counted by a CRT
// debug allocation hook. The hook allocates nothing.
struct AllocationCount {
  std::atomic<std::uint32_t> thread{0};
  std::atomic<std::uint32_t> count{0};
};

[[nodiscard]] AllocationCount& TheCount() noexcept {
  static AllocationCount count;
  return count;
}

int __cdecl CountAllocation(int type, void* /*user*/, std::size_t /*size*/, int /*block*/,
                            long /*request*/, const unsigned char* /*file*/, int /*line*/) {
  AllocationCount& counted = TheCount();
  if ((type == _HOOK_ALLOC || type == _HOOK_REALLOC) &&
      counted.thread.load() == native::CurrentThreadId()) {
    ++counted.count;
  }
  return TRUE;
}

// Counts the calling thread's CRT allocations while it lives.
class CountedScope {
 public:
  CountedScope() noexcept : previous_(_CrtSetAllocHook(CountAllocation)) {
    TheCount().count.store(0);
    TheCount().thread.store(native::CurrentThreadId());
  }
  CountedScope(const CountedScope&) = delete;
  CountedScope& operator=(const CountedScope&) = delete;
  CountedScope(CountedScope&&) = delete;
  CountedScope& operator=(CountedScope&&) = delete;
  ~CountedScope() {
    TheCount().thread.store(0);
    _CrtSetAllocHook(previous_);
  }

  [[nodiscard]] std::uint32_t count() const noexcept { return TheCount().count.load(); }

 private:
  _CRT_ALLOC_HOOK previous_;
};
#else
constexpr bool kCountsAllocations = false;

// Counts nothing: the build has no hook.
class CountedScope {
 public:
  [[nodiscard]] static std::uint32_t count() noexcept { return 0; }
};
#endif

// Positive control: the counter sees an allocation on the counting thread.
TEST(StackCaptureLockTest, AllocationCounterSeesAnAllocation) {
  if constexpr (!kCountsAllocations) {
    GTEST_SKIP() << "no CRT debug allocation hook in this build";
  } else {
    const CountedScope counted;
    const auto allocated = std::make_unique<int>(1);
    EXPECT_GE(counted.count(), 1U);
    EXPECT_EQ(*allocated, 1);
  }
}

// An event, or an exception carrying the creation's error, which fails the test that made it.
[[nodiscard]] native::KernelEvent NewEvent() {
  Result<native::KernelEvent> event = native::KernelEvent::Create();
  if (!event) {
    throw std::runtime_error(::testing::PrintToString(event.error().ToString()));
  }
  return *std::move(event);
}

// A helper thread for the work done while a holder holds a lock. It starts, and passes its own
// thread attach and start-up allocations, before the lock is taken: started() returns once the
// thread runs, and the thread then waits for Run. Run sets `go` (one system call, no
// allocation), waits up to kWorkBound, and on expiry resumes `holder` until it runs, since the
// work can be blocked inside a capture's suspend window with the holder suspended; the holder's
// hold then times out and frees the lock. Holders run past their hold only while suspended.
class LockedWork {
 public:
  template <typename Work>
  explicit LockedWork(Work work)
      : thread_([this, work = std::move(work)]() mutable {
          ready_.Set();
          static_cast<void>(go_.WaitFor(std::nullopt));
          if (!skip_.load()) {
            work();
          }
          done_.Set();
        }) {}
  LockedWork(const LockedWork&) = delete;
  LockedWork& operator=(const LockedWork&) = delete;
  LockedWork(LockedWork&&) = delete;
  LockedWork& operator=(LockedWork&&) = delete;
  // Lets an unrun helper end; the join waits for a run one once the holder has let go.
  ~LockedWork() {
    skip_.store(!ran_);
    go_.Set();
  }

  // Waits until the helper runs; true when it does. Call before taking the lock.
  [[nodiscard]] bool started() const { return ready_.WaitFor(kWorkBound); }

  // Runs the work; false when it has not finished within kWorkBound.
  [[nodiscard]] bool Run(native::ThreadHandle holder) {
    ran_ = true;
    go_.Set();
    if (done_.WaitFor(kWorkBound)) {
      return true;
    }
    for (DWORD previous = ResumeThread(holder); previous != kResumeFailed && previous > 1;
         previous = ResumeThread(holder)) {
    }
    return false;
  }

 private:
  native::KernelEvent ready_ = NewEvent();
  native::KernelEvent go_ = NewEvent();
  native::KernelEvent done_ = NewEvent();
  std::atomic<bool> skip_{false};
  bool ran_ = false;
  std::jthread thread_;  // Last: starts after the members it reads.
};

// Under emulation MakeStackCapture gives the unavailable capture, which suspends nothing and
// allocates its error, so it can wait on the heap lock without deadlock: the heap-lock test then
// checks only its result, no frames and ERROR_NOT_SUPPORTED, and not the walker's allocation and
// timing contract. Its allocation takes no loader lock, so the loader-lock timing check stands.
void ExpectUnavailable(const std::optional<std::size_t>& count,
                       const std::optional<std::uint32_t>& error) {
  EXPECT_FALSE(count.has_value());
  EXPECT_EQ(error, std::optional<std::uint32_t>(ERROR_NOT_SUPPORTED));
}

// The holder takes HeapLock on the process heap. The module list is read and the helper started
// before; between the holder taking the lock and the release, this thread only sets an event and
// waits. The helper runs the capture, which must not allocate: a CRT allocation on that thread is
// counted in Debug builds, and a heap call that takes the lock blocks until the hold ends.
TEST(StackCaptureLockTest, CapturesAThreadHoldingTheHeapLock) {
  const Result<native::ModuleMap> modules = native::ModuleMap::OfThisProcess();
  ASSERT_TRUE(modules.has_value()) << ::testing::PrintToString(modules.error().ToString());
  const Result<LockHold> hold = LockHold::Create(kHold);
  ASSERT_TRUE(hold.has_value());
  const std::unique_ptr<native::StackCapture> capture = native::MakeStackCapture();
  std::atomic<native::ThreadHandle> target{nullptr};
  std::optional<std::size_t> count;
  std::optional<std::uint32_t> error;
  std::uint32_t allocations = 0;
  LockedWork work([&capture, &modules, &target, &count, &error, &allocations] {
    const CountedScope counted;
    const Result<std::span<const std::uintptr_t>> frames =
        capture->Capture(target.load(), *modules);
    if (frames) {
      count = frames->size();
    } else {
      error = frames.error().code();
    }
    allocations = counted.count();
  });
  ASSERT_TRUE(work.started());
  std::atomic<bool> locked{false};
  std::jthread holder([&hold, &locked] {
    locked = HeapLock(GetProcessHeap()) != 0;
    hold->holding.Set();
    if (!locked) {
      return;
    }
    if (!hold->release.WaitFor(hold->hold)) {
      hold->timed_out.Set();
    }
    HeapUnlock(GetProcessHeap());
  });
  target.store(holder.native_handle());
  if (!hold->holding.WaitFor(kHold) || !locked.load()) {
    hold->release.Set();
    FAIL() << "the holder did not take the heap lock";
  }
  const bool finished = work.Run(target.load());
  hold->release.Set();
  holder.join();
  ASSERT_TRUE(finished) << "the capture blocked while the holder held the heap lock";
  if (test_support::RunsEmulated()) {
    ExpectUnavailable(count, error);
    return;
  }
  EXPECT_FALSE(hold->TimedOut()) << "the capture waited for the heap lock";
  if constexpr (kCountsAllocations) {
    EXPECT_EQ(allocations, 0U) << "the capture allocated";
  }
  ASSERT_TRUE(count.has_value()) << "capture error " << error.value_or(0);
  EXPECT_GE(count.value_or(0), 2U);
}

// The holder parks in its start-up TLS callback with the loader lock held. The helper, started
// before the park is armed, reads the module list and runs the capture while it holds the lock;
// ShutdownTest.JoinExpiryWithTheLoaderLockHeldEndsTheProcess shows the lock is held (a thread
// that ends cannot exit meanwhile).
TEST(StackCaptureLockTest, CapturesAThreadHoldingTheLoaderLock) {
  const Result<LockHold> park = LockHold::Create(kHold);
  ASSERT_TRUE(park.has_value());
  const std::unique_ptr<native::StackCapture> capture = native::MakeStackCapture();
  std::atomic<native::ThreadHandle> target{nullptr};
  bool modules_read = false;
  std::optional<std::size_t> count;
  std::optional<std::uint32_t> error;
  LockedWork work([&capture, &target, &modules_read, &count, &error] {
    const Result<native::ModuleMap> modules = native::ModuleMap::OfThisProcess();
    modules_read = modules.has_value();
    if (modules) {
      const Result<std::span<const std::uintptr_t>> frames =
          capture->Capture(target.load(), *modules);
      if (frames) {
        count = frames->size();
      } else {
        error = frames.error().code();
      }
    }
  });
  ASSERT_TRUE(work.started());
  test_util::ParkNextThreadStart(*park);
  std::jthread holder([] {});
  target.store(holder.native_handle());
  if (!park->holding.WaitFor(kHold)) {
    test_util::DisarmThreadStartPark();
    park->release.Set();
    FAIL() << "the TLS callback did not run";
  }
  const bool finished = work.Run(target.load());
  park->release.Set();
  holder.join();
  ASSERT_TRUE(finished) << "the module list or capture blocked on the loader lock";
  EXPECT_FALSE(park->TimedOut()) << "the module list or capture waited for the loader lock";
  EXPECT_TRUE(modules_read);
  if (test_support::RunsEmulated()) {
    ExpectUnavailable(count, error);
    return;
  }
  ASSERT_TRUE(count.has_value()) << "capture error " << error.value_or(0);
  EXPECT_GE(count.value_or(0), 2U);
}

// Submit starts a pool thread (_beginthreadex) while another thread holds the loader lock: the
// call returns at once; the new thread starts once the lock is free.
TEST(StackCaptureLockTest, SubmitReturnsWhileTheLoaderLockIsHeld) {
  test_support::RecordingLogSink log;
  Workers workers({.io_threads = 1}, log);
  const Result<LockHold> park = LockHold::Create(kHold);
  ASSERT_TRUE(park.has_value());
  test_util::ParkNextThreadStart(*park);
  std::jthread holder([] {});
  if (!park->holding.WaitFor(kHold)) {
    test_util::DisarmThreadStartPark();
    park->release.Set();
    FAIL() << "the TLS callback did not run";
  }
  const auto start = std::chrono::steady_clock::now();
  const OperationHandle task =
      workers.Submit(Pool::kIo, L"started-under-lock", [](const std::stop_token& /*stop*/) {});
  const auto elapsed = std::chrono::steady_clock::now() - start;
  park->release.Set();
  holder.join();
  EXPECT_FALSE(park->TimedOut()) << "Submit waited for the loader lock";
  EXPECT_LT(elapsed, kSubmitBound);
  EXPECT_TRUE(test_util::WaitFinished(task));
  EXPECT_EQ(task.status(), OperationStatus::kSucceeded);
  workers.Shutdown(Trigger::kRunEnd);
}

}  // namespace
}  // namespace qi::workers
