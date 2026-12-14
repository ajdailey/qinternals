#pragma once

#include <cstdint>
#include <expected>
#include <stdexcept>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/services/busy.h"
#include "qi/services/operation.h"
#include "qi/workers/dispatcher.h"

namespace qi::services::detail {

inline constexpr std::uint32_t kErrorInternal = 1359;  // ERROR_INTERNAL_ERROR

// Posts one operation's result to the controller thread exactly once, as a task named `name`.
// Deliver posts the result; Fail posts the failure of a task that threw; a Delivery destroyed
// before either (its task dropped unrun: canceled while queued, or refused at shutdown) posts
// ERROR_CANCELLED. The posted task releases `busy` and then runs the completion, so the completion
// reads the lowered counts. When the Dispatcher drops the posted task, `busy` is released where the
// task is destroyed. When the post itself fails (out of memory), the guard is released on the
// worker and nothing publishes, so the controller's view shows the busy state it last received
// until its next publication. The Dispatcher outlives the Delivery.
//
// `stated` is the operation's busy kind as its submission site states it, which BusyCoverageTest
// reads against its table. The constructor throws std::logic_error when `busy` differs: a guard
// raising the busy count for Busy::kBusy, an empty or continuous one for Busy::kContinuous.
template <typename T>
class Delivery {
 public:
  Delivery(workers::Dispatcher& dispatcher, workers::TaskName name, std::uint64_t generation,
           BusyGuard busy, Busy stated, Completion<T> done)
      : dispatcher_(&dispatcher),
        name_(name),
        generation_(generation),
        busy_(Checked(std::move(busy), stated)),
        done_(std::move(done)) {}
  Delivery(const Delivery&) = delete;
  Delivery& operator=(const Delivery&) = delete;
  Delivery(Delivery&&) = delete;
  Delivery& operator=(Delivery&&) = delete;
  ~Delivery() {
    try {
      Deliver(std::unexpected(Error::Win32(kErrorCancelled, L"canceled before it ran")));
    } catch (...) {
      busy_.Release();  // Out of memory building the error.
    }
  }

  // Posts `result`; later calls do nothing.
  void Deliver(Result<T> result) noexcept {
    if (delivered_) {
      return;
    }
    delivered_ = true;
    try {
      dispatcher_->Post(name_, [busy = std::move(busy_), done = std::move(done_),
                                generation = generation_, value = std::move(result)]() mutable {
        busy.Release();
        done(generation, std::move(value));
      });
    } catch (...) {
      // Out of memory: the completion is lost and the guard released here.
      busy_.Release();
    }
  }

  // Posts the failure of a task that threw, with the exception's text.
  void Fail(std::wstring text) noexcept {
    try {
      Deliver(std::unexpected(Error::Win32(kErrorInternal, std::move(text))));
    } catch (...) {
      busy_.Release();
    }
  }

 private:
  [[nodiscard]] static BusyGuard Checked(BusyGuard busy, Busy stated) {
    if (busy.raises_busy() != (stated == Busy::kBusy)) {
      throw std::logic_error("the busy guard differs from the busy kind its site states");
    }
    return busy;
  }

  workers::Dispatcher* dispatcher_;
  workers::TaskName name_;
  std::uint64_t generation_;
  BusyGuard busy_;
  Completion<T> done_;
  bool delivered_ = false;
};

}  // namespace qi::services::detail
