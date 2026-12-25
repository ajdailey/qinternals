#include "qi/etw/consumer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "closable_sink.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/etw_calls.h"
#include "qi/native/etw_owners.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorCancelled = 1223;        // ERROR_CANCELLED
constexpr std::uint32_t kErrorOperationAborted = 995;  // ERROR_OPERATION_ABORTED

// A real-time trace. Process reads the handle under the lock and calls ProcessTrace outside it.
// A Close in between leaves ProcessTrace a closed handle, which it refuses at once (Assumed, not
// measured; the window is a few instructions).
class RealTimeSource final : public TraceSource {
 public:
  RealTimeSource(native::EtwTrace trace, std::shared_ptr<detail::ClosableSink> sink)
      : trace_(std::move(trace)), sink_(std::move(sink)) {}
  RealTimeSource(const RealTimeSource&) = delete;
  RealTimeSource& operator=(const RealTimeSource&) = delete;
  RealTimeSource(RealTimeSource&&) = delete;
  RealTimeSource& operator=(RealTimeSource&&) = delete;
  ~RealTimeSource() override = default;

  Result<void> Process() override {
    std::uint64_t handle = native::EtwTrace::kInvalid;
    {
      const std::scoped_lock lock(mutex_);
      if (!trace_.IsOpen()) {
        return std::unexpected(Error::Win32(kErrorCancelled, L"ProcessTrace: trace closed"));
      }
      handle = trace_.handle();
    }
    return native::ProcessRealTimeTrace(handle);
  }

  void Close() noexcept override {
    sink_->Close();  // First: CloseTrace still delivers what is queued.
    native::EtwTrace closing;
    {
      const std::scoped_lock lock(mutex_);
      closing = std::move(trace_);
    }
    // `closing` calls CloseTrace here, outside the lock.
  }

 private:
  std::mutex mutex_;  // Guards trace_; held for no call.
  native::EtwTrace trace_;
  std::shared_ptr<detail::ClosableSink> sink_;  // Outlives every ProcessTrace on trace_.
};

}  // namespace

struct Consumer::State {
  std::shared_ptr<TraceSource> source;
  ConsumerEnded ended;
  std::function<void()> calling;
  std::atomic<bool> closed{false};
  std::atomic<bool> drained{false};  // Process returned before any Close.
  std::mutex mutex;                  // Guards finished and failure; held for no call.
  std::condition_variable changed;
  bool finished = false;  // The thread's task has returned, or never runs.
  std::optional<Error> failure;

  void Close() noexcept {
    closed.store(true);
    source->Close();
  }

  void Finish() noexcept {
    {
      const std::scoped_lock lock(mutex);
      finished = true;
    }
    changed.notify_all();
  }
};

Result<std::shared_ptr<TraceSource>> OpenRealTimeSource(
    const std::wstring& session_name, std::shared_ptr<native::EtwEventSink> sink) {
  auto closable = std::make_shared<detail::ClosableSink>(std::move(sink));
  Result<native::EtwTrace> trace = native::OpenRealTimeTrace(session_name, *closable);
  if (!trace) {
    return std::unexpected(trace.error());
  }
  return std::make_shared<RealTimeSource>(*std::move(trace), std::move(closable));
}

Consumer::Consumer(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}

Consumer& Consumer::operator=(Consumer&& other) noexcept {
  if (this != &other) {
    Close();
    state_ = std::move(other.state_);
  }
  return *this;
}

Consumer::~Consumer() { Close(); }

Result<Consumer> Consumer::Start(workers::Workers& workers, std::wstring_view kind,
                                 std::shared_ptr<TraceSource> source, ConsumerEnded ended,
                                 std::function<void()> calling) {
  // Marks the task finished when the task closure is destroyed: after the task returns or throws,
  // after Workers skips a task whose thread first runs past shutdown step 2, and when Workers
  // refuses the thread.
  class FinishOnDestroy {
   public:
    explicit FinishOnDestroy(std::shared_ptr<State> finishing) noexcept
        : state_(std::move(finishing)) {}
    FinishOnDestroy(const FinishOnDestroy&) = delete;
    FinishOnDestroy& operator=(const FinishOnDestroy&) = delete;
    FinishOnDestroy(FinishOnDestroy&&) = delete;
    FinishOnDestroy& operator=(FinishOnDestroy&&) = delete;
    ~FinishOnDestroy() { state_->Finish(); }

   private:
    std::shared_ptr<State> state_;
  };
  auto state = std::make_shared<State>();
  state->source = std::move(source);
  state->ended = std::move(ended);
  state->calling = std::move(calling);
  const workers::OperationHandle thread = workers.Dedicated(
      std::format(L"etw-{}", kind),
      [state, finish = std::make_shared<FinishOnDestroy>(state)](const std::stop_token& stop) {
        // Shutdown step 2 stops the token: closing the source ends ProcessTrace.
        const std::stop_callback on_stop(stop, [&state]() noexcept { state->Close(); });
        if (state->calling) {
          state->calling();
        }
        const Result<void> processed = state->source->Process();
        if (state->closed.load()) {
          return;
        }
        const Error error = processed ? Error::Win32(kErrorOperationAborted,
                                                     L"ProcessTrace returned: the session stopped")
                                      : processed.error();
        if (error.code() != kErrorOperationAborted) {
          const std::scoped_lock lock(state->mutex);
          state->failure = error;
        }
        state->drained.store(true);
        state->ended(error);
      });
  if (thread.status() == workers::OperationStatus::kRefused) {
    state->Close();
    return std::unexpected(
        Error::Win32(kErrorCancelled, std::format(L"qi-etw-{}: shutdown has begun", kind)));
  }
  return Consumer(std::move(state));
}

void Consumer::Close() noexcept {
  if (state_) {
    state_->Close();
  }
}

bool Consumer::WaitEnded(std::chrono::milliseconds bound) const {
  if (!state_) {
    return true;
  }
  std::unique_lock lock(state_->mutex);
  return state_->changed.wait_for(lock, bound, [this] { return state_->finished; });
}

bool Consumer::Drained() const noexcept { return !state_ || state_->drained.load(); }

std::optional<Error> Consumer::Failure() const {
  if (!state_) {
    return std::nullopt;
  }
  const std::scoped_lock lock(state_->mutex);
  return state_->failure;
}

}  // namespace qi::etw
