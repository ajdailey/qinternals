#pragma once

#include <atomic>
#include <memory>
#include <utility>

#include "qi/native/etw_calls.h"

namespace qi::etw::detail {

// Hands each event to `sink` until Close. CloseTrace does not end the delivery of the events
// already queued: they are dropped here, before any decoding.
class ClosableSink final : public native::EtwEventSink {
 public:
  explicit ClosableSink(std::shared_ptr<native::EtwEventSink> sink) noexcept
      : sink_(std::move(sink)) {}
  ClosableSink(const ClosableSink&) = delete;
  ClosableSink& operator=(const ClosableSink&) = delete;
  ClosableSink(ClosableSink&&) = delete;
  ClosableSink& operator=(ClosableSink&&) = delete;
  ~ClosableSink() = default;

  void OnEvent(const native::EtwEvent& event) noexcept override {
    if (!closed_.load()) {
      sink_->OnEvent(event);
    }
  }
  // Any thread; does not wait: an event `sink` is handling at that moment is finished.
  void Close() noexcept { closed_.store(true); }

 private:
  std::shared_ptr<native::EtwEventSink> sink_;
  std::atomic<bool> closed_{false};
};

}  // namespace qi::etw::detail
