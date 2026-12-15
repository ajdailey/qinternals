#pragma once

#include <chrono>
#include <condition_variable>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>

#include "delivery.h"
#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/services/operation.h"

namespace qi::services::detail {

inline constexpr std::chrono::milliseconds kAnswerPoll{50};

// One call that can block without end and its answer, shared by the DedicatedAbandonable thread
// that makes the call and the task that waits for the answer and can give up once `stop`, the
// task's token, is requested. Each holds it by shared_ptr: an answer that arrives after the task
// gave up is destroyed with the last of them. The call must hold what it uses by shared_ptr, and
// not log: the shutdown can leave its thread behind.
template <typename T>
class AbandonableCall {
 public:
  using Call = std::function<Result<T>()>;

  AbandonableCall(Call call, std::stop_token stop)
      : call_(std::move(call)), stop_(std::move(stop)) {}

  // The calling thread: makes the call and keeps the answer; a throw is kept as an error and
  // rethrown. What the call holds is destroyed before the answer shows. Does nothing once `stop`
  // is requested. Call once.
  void Run() {
    if (stop_.stop_requested()) {
      return;  // Wait reads the same token.
    }
    try {
      Answer(MakeCall());
    } catch (...) {
      Answer(std::unexpected(Error::Win32(kErrorInternal, CurrentExceptionText())));
      throw;
    }
  }

  // The waiting task: the answer, or ERROR_CANCELLED once `stop` is requested, read every
  // kAnswerPoll. Call once.
  [[nodiscard]] Result<T> Wait() {
    std::unique_lock lock(mutex_);
    while (!answer_) {
      if (stop_.stop_requested()) {
        return std::unexpected(Error::Win32(kErrorCancelled, L"call canceled"));
      }
      static_cast<void>(answered_.wait_for(lock, kAnswerPoll));
    }
    return *std::move(answer_);
  }

 private:
  [[nodiscard]] Result<T> MakeCall() {
    const Call call = std::exchange(call_, nullptr);
    return call();
  }
  void Answer(Result<T> answer) {
    {
      const std::scoped_lock lock(mutex_);
      answer_ = std::move(answer);
    }
    answered_.notify_one();
  }

  Call call_;
  std::stop_token stop_;

  std::mutex mutex_;  // Guards answer_.
  std::condition_variable answered_;
  std::optional<Result<T>> answer_;
};

}  // namespace qi::services::detail
