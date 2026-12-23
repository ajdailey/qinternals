#include "qi/workers/terminable.h"

#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "qi/common/exception_text.h"
#include "task_wrapper.h"
#include "thread_registry.h"

namespace qi::workers {
namespace {

[[nodiscard]] native::KernelEvent CreateEvent() {
  Result<native::KernelEvent> event = native::KernelEvent::Create();
  if (!event) {
    throw std::system_error(static_cast<int>(event.error().code()), std::system_category(),
                            "CreateEventW");
  }
  return std::move(*event);
}

}  // namespace

bool InCall::Enter() noexcept {
  CallState expected = CallState::kQueued;
  if (!state_->compare_exchange_strong(expected, CallState::kInCall)) {
    reused_ = true;
    return false;
  }
  entered_->Set();
  return true;
}

void InCall::Leave() noexcept {
  CallState expected = CallState::kInCall;
  if (!state_->compare_exchange_strong(expected, CallState::kLeft)) {
    native::ParkCurrentThread();
  }
}

TerminableWorker::TerminableWorker(detail::ThreadRegistry& registry, std::wstring name,
                                   std::chrono::milliseconds deadline, LogSink& log)
    : registry_(&registry),
      name_(std::move(name)),
      deadline_(deadline),
      log_(&log),
      entered_(CreateEvent()),
      done_(CreateEvent()) {
  const std::scoped_lock lock(mutex_);
  static_cast<void>(StartThread());
}

TerminableWorker::~TerminableWorker() = default;

bool TerminableWorker::StartThread() {
  thread_ = registry_->Start(
      name_, [this](detail::ThreadEntry& /*self*/, const std::stop_token& stop) { Run(stop); });
  if (thread_ == nullptr) {
    return false;
  }
  ++started_;
  return true;
}

void TerminableWorker::Run(const std::stop_token& stop) {
  for (;;) {
    CallFunction* call = nullptr;
    {
      std::unique_lock lock(mutex_);
      if (!changed_.wait(lock, stop, [this] { return pending_ != nullptr; })) {
        thread_ = nullptr;  // Under the lock, so a Call sees no thread and returns kStopped.
        return;
      }
      call = std::exchange(pending_, nullptr);
    }
    InCall in_call(state_, entered_);
    bool failed = false;
    try {
      (*call)(in_call);
      if (in_call.reused()) {
        failed = true;
        if (log_->Enabled(LogLevel::kError)) {
          log_->Write(LogLevel::kError, detail::kLogComponent,
                      std::format(L"{}: call failed: InCall::Run called twice", name_));
        }
      }
    } catch (...) {
      failed = true;
      if (log_->Enabled(LogLevel::kError)) {
        log_->Write(LogLevel::kError, detail::kLogComponent,
                    std::format(L"{}: call failed: {}", name_, CurrentExceptionText()));
      }
    }
    failed_.store(failed);
    done_.Set();
  }
}

CallOutcome TerminableWorker::Call(CallFunction call,
                                   std::optional<std::chrono::milliseconds> deadline) {
  {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return !busy_; });
    if (thread_ == nullptr) {
      return CallOutcome::kStopped;
    }
    busy_ = true;
    state_.store(CallState::kQueued);
    entered_.Reset();
    done_.Reset();
    pending_ = &call;
  }
  changed_.notify_all();
  const auto idle = wil::scope_exit([this] {
    {
      const std::scoped_lock lock(mutex_);
      busy_ = false;
    }
    changed_.notify_all();
  });
  return Await(std::min(deadline.value_or(deadline_), deadline_));
}

CallOutcome TerminableWorker::Await(std::chrono::milliseconds deadline) {
  const auto finished = [this] {
    return failed_.load() ? CallOutcome::kFailed : CallOutcome::kCompleted;
  };
  // Before the call enters InCall::Run the thread is never ended: no deadline.
  if (native::KernelEvent::WaitForEither(entered_, done_, std::nullopt) == 1 ||
      done_.WaitFor(deadline)) {
    return finished();
  }
  CallState expected = CallState::kInCall;
  if (!state_.compare_exchange_strong(expected, CallState::kAbandoned)) {
    // The call left the blocking region just in time.
    static_cast<void>(done_.WaitFor(std::nullopt));
    return finished();
  }
  // From here the thread is inside the blocking call or parked in Leave, holding no lock.
  detail::ThreadEntry* ended = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    ended = std::exchange(thread_, nullptr);
  }
  const Result<void> terminated = registry_->Terminate(ended);
  const std::uint64_t count = ++abandoned_;
  bool replaced = false;
  {
    const std::scoped_lock lock(mutex_);
    replaced = StartThread();
  }
  if (!terminated && log_->Enabled(LogLevel::kError)) {
    log_->Write(LogLevel::kError, detail::kLogComponent,
                std::format(L"{}: {}", name_, terminated.error().ToString()));
  }
  if (log_->Enabled(LogLevel::kInfo)) {
    log_->Write(LogLevel::kInfo, detail::kLogComponent,
                std::format(L"{}: call abandoned after {} ms in its blocking call ({} abandoned); "
                            L"{}",
                            name_, deadline.count(), count,
                            replaced ? L"thread replaced" : L"no replacement, shutting down"));
  }
  return CallOutcome::kAbandoned;
}

}  // namespace qi::workers
