// Consumer on Workers over a fake source that blocks in Process until closed: Close ends the
// thread without `ended`; events queued at a close never reach the sink, those of a source that
// ends by itself all do; a source that returns by itself runs `ended` once; WaitEnded returns once
// the thread's task has, or once Workers skipped it; only an end before any close reads as drained;
// Workers' shutdown closes the source and leaves no qi-etw thread; a start after the shutdown began
// is refused.

#include "qi/etw/consumer.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "closable_sink.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

constexpr std::chrono::seconds kBound{5};
constexpr std::uint32_t kErrorCancelled = 1223;
constexpr std::uint32_t kErrorBadLength = 24;

// Blocks in Process until Close, or returns `ends_with` at once when set.
class FakeSource final : public TraceSource {
 public:
  explicit FakeSource(std::optional<Result<void>> ends_with = std::nullopt)
      : ends_with_(std::move(ends_with)) {}

  Result<void> Process() override {
    std::unique_lock lock(mutex_);
    processing_ = true;
    changed_.notify_all();
    if (ends_with_) {
      return *ends_with_;
    }
    changed_.wait(lock, [this] { return closed_; });
    return std::unexpected(Error::Win32(kErrorCancelled, L"ProcessTrace"));
  }
  void Close() noexcept override {
    const std::scoped_lock lock(mutex_);
    closed_ = true;
    ++closes_;
    changed_.notify_all();
  }

  [[nodiscard]] bool WaitProcessing(std::chrono::milliseconds bound = kBound) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, bound, [this] { return processing_; });
  }
  [[nodiscard]] int closes() {
    const std::scoped_lock lock(mutex_);
    return closes_;
  }

 private:
  std::optional<Result<void>> ends_with_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool processing_ = false;
  bool closed_ = false;
  int closes_ = 0;
};

// The errors `ended` received, waited for with a bound.
class EndedCalls {
 public:
  [[nodiscard]] ConsumerEnded Callback() {
    return [this](const Error& error) {
      const std::scoped_lock lock(mutex_);
      errors_.push_back(error);
      changed_.notify_all();
    };
  }
  [[nodiscard]] std::vector<Error> WaitForOne() {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, kBound, [this] { return !errors_.empty(); });
    return errors_;
  }
  [[nodiscard]] std::vector<Error> errors() {
    const std::scoped_lock lock(mutex_);
    return errors_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<Error> errors_;
};

TEST(ConsumerTest, CloseEndsTheThreadWithoutEnded) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  {
    workers::Workers workers({}, log);
    auto source = std::make_shared<FakeSource>();
    Result<Consumer> consumer = Consumer::Start(workers, L"test", source, ended.Callback());
    ASSERT_TRUE(consumer.has_value());
    ASSERT_TRUE(source->WaitProcessing());
    EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-etw-test"});
    consumer->Close();
    EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
    EXPECT_FALSE(consumer->Drained());
    workers.Shutdown(workers::Trigger::kRunEnd);
  }
  EXPECT_TRUE(ended.errors().empty());
}

TEST(ConsumerTest, ASourceThatEndsByItselfRunsEndedOnce) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  auto source = std::make_shared<FakeSource>(
      Result<void>(std::unexpected(Error::Win32(kErrorBadLength, L"ProcessTrace"))));
  Result<Consumer> consumer = Consumer::Start(workers, L"test", source, ended.Callback());
  ASSERT_TRUE(consumer.has_value());
  const std::vector<Error> errors = ended.WaitForOne();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors.at(0).code(), kErrorBadLength);
  EXPECT_TRUE(consumer->WaitEnded(kBound));
  consumer->Close();
  EXPECT_TRUE(consumer->Drained()) << "the close came after the end";
  EXPECT_EQ(consumer->Failure().value_or(Error::Win32(0, L"none")).code(), kErrorBadLength);
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(ended.errors().size(), 1U);
}

TEST(ConsumerTest, CallingRunsRightBeforeProcess) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  auto source = std::make_shared<FakeSource>();
  std::atomic<bool> called{false};
  std::atomic<bool> processing{false};
  Result<Consumer> consumer =
      Consumer::Start(workers, L"test", source, ended.Callback(), [&called, &processing, &source] {
        processing.store(source->WaitProcessing(std::chrono::milliseconds{0}));
        called.store(true);
      });
  ASSERT_TRUE(consumer.has_value());
  ASSERT_TRUE(source->WaitProcessing());
  EXPECT_TRUE(called.load());
  EXPECT_FALSE(processing.load());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(ConsumerTest, TheShutdownClosesTheSourceAndLeavesNoThread) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  auto source = std::make_shared<FakeSource>();
  std::optional<Result<Consumer>> consumer;
  {
    workers::Workers workers({}, log);
    consumer = Consumer::Start(workers, L"test", source, ended.Callback());
    ASSERT_TRUE(consumer->has_value());
    ASSERT_TRUE(source->WaitProcessing());
    workers.Shutdown(workers::Trigger::kWindowClose);
    EXPECT_GE(source->closes(), 1);
    EXPECT_FALSE((*consumer)->Drained());
  }
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  consumer.reset();
}

TEST(ConsumerTest, WaitEndedWaitsForTheThreadToReturn) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  auto source = std::make_shared<FakeSource>();
  Result<Consumer> consumer = Consumer::Start(workers, L"test", source, ended.Callback());
  ASSERT_TRUE(consumer.has_value());
  ASSERT_TRUE(source->WaitProcessing());
  EXPECT_FALSE(consumer->WaitEnded(std::chrono::milliseconds(50)));
  consumer->Close();
  EXPECT_TRUE(consumer->WaitEnded(kBound));
  EXPECT_TRUE(Consumer::Start(workers, L"test",
                              std::make_shared<FakeSource>(Result<void>(
                                  std::unexpected(Error::Win32(kErrorBadLength, L"ProcessTrace")))),
                              ended.Callback())
                  ->WaitEnded(kBound));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// A gate a thread waits at.
class Gate {
 public:
  void Wait() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return open_; });
  }
  void Open() {
    const std::scoped_lock lock(mutex_);
    open_ = true;
    changed_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool open_ = false;
};

constexpr int kQueued = 1000;

// Counts its events; the first waits until the gate opens.
class GatedSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& /*event*/) noexcept override {
    if (events_.fetch_add(1) == 0) {
      reached_.Open();
      gate_.Wait();
    }
  }
  void WaitReached() { reached_.Wait(); }
  void Release() { gate_.Open(); }
  [[nodiscard]] int events() const noexcept { return events_.load(); }

 private:
  std::atomic<int> events_{0};
  Gate reached_;
  Gate gate_;
};

// Delivers kQueued events whatever is closed meanwhile, as ProcessTrace does with what is queued.
class QueuedSource final : public TraceSource {
 public:
  explicit QueuedSource(std::shared_ptr<native::EtwEventSink> sink) : sink_(std::move(sink)) {}

  Result<void> Process() override {
    for (int i = 0; i < kQueued; ++i) {
      sink_.OnEvent({});
    }
    return {};
  }
  void Close() noexcept override { sink_.Close(); }

 private:
  detail::ClosableSink sink_;
};

TEST(ConsumerTest, EventsQueuedAtACloseDoNotReachTheSink) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  const auto sink = std::make_shared<GatedSink>();
  Result<Consumer> consumer =
      Consumer::Start(workers, L"test", std::make_shared<QueuedSource>(sink), ended.Callback());
  ASSERT_TRUE(consumer.has_value());
  sink->WaitReached();
  consumer->Close();
  sink->Release();
  EXPECT_TRUE(consumer->WaitEnded(kBound));
  EXPECT_EQ(sink->events(), 1);
  EXPECT_FALSE(consumer->Drained());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(ConsumerTest, WithoutACloseEveryQueuedEventReachesTheSink) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  const auto sink = std::make_shared<GatedSink>();
  sink->Release();
  Result<Consumer> consumer =
      Consumer::Start(workers, L"test", std::make_shared<QueuedSource>(sink), ended.Callback());
  ASSERT_TRUE(consumer.has_value());
  EXPECT_TRUE(consumer->WaitEnded(kBound));
  EXPECT_EQ(sink->events(), kQueued);
  EXPECT_TRUE(consumer->Drained());
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// Workers skips the task of a thread that first runs past shutdown step 2: the consumer still
// reads ended, so step 4 waits for nothing.
TEST(ConsumerTest, ASkippedTaskEndsTheConsumer) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  auto gate = std::make_shared<Gate>();
  workers::Workers workers({.before_dedicated_task = [gate] { gate->Wait(); }}, log);
  workers.AddShutdownStep(workers::Phase::kCancel, L"open the gate", [gate] { gate->Open(); });
  auto source = std::make_shared<FakeSource>();
  Result<Consumer> consumer = Consumer::Start(workers, L"test", source, ended.Callback());
  ASSERT_TRUE(consumer.has_value());
  std::optional<bool> ended_at_step4;
  workers.AddShutdownStep(workers::Phase::kStopSessions, L"read the consumer", [&] {
    ended_at_step4 = consumer->WaitEnded(std::chrono::milliseconds(0));
  });
  workers.Shutdown(workers::Trigger::kWindowClose);
  EXPECT_EQ(ended_at_step4, std::optional<bool>(true));
  EXPECT_FALSE(consumer->Drained()) << "nothing read its buffers";
  EXPECT_FALSE(source->WaitProcessing(std::chrono::milliseconds(0)));
  EXPECT_TRUE(ended.errors().empty());
}

TEST(ConsumerTest, AStartAfterTheShutdownBeganIsRefusedAndClosesTheSource) {
  test_support::RecordingLogSink log;
  EndedCalls ended;
  workers::Workers workers({}, log);
  workers.Shutdown(workers::Trigger::kRunEnd);
  auto source = std::make_shared<FakeSource>();
  const Result<Consumer> consumer = Consumer::Start(workers, L"test", source, ended.Callback());
  ASSERT_FALSE(consumer.has_value());
  EXPECT_EQ(consumer.error().code(), kErrorCancelled);
  EXPECT_EQ(source->closes(), 1);
}

}  // namespace
}  // namespace qi::etw
