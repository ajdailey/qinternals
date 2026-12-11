#pragma once

#include <mutex>
#include <string_view>

#include "qi/common/log_sink.h"

namespace qi::workers::detail {

// Forwards to the program's LogSink until Detach, then drops every line. A thread that can
// outlive Workers and the program's log (a DedicatedAbandonable thread, its naming and its task
// wrapper) logs through it, holding it by shared_ptr. mutex_ is held across each forwarded call,
// so Detach returns only once no call is in the target.
class ForwardingLogSink final : public LogSink {
 public:
  explicit ForwardingLogSink(LogSink& target) noexcept : target_(&target) {}

  [[nodiscard]] bool Enabled(LogLevel level) const noexcept override {
    const std::scoped_lock lock(mutex_);
    return target_ != nullptr && target_->Enabled(level);
  }
  void Write(LogLevel level, std::wstring_view component,
             std::wstring_view message) noexcept override {
    const std::scoped_lock lock(mutex_);
    if (target_ != nullptr) {
      target_->Write(level, component, message);
    }
  }
  void Detach() noexcept {
    const std::scoped_lock lock(mutex_);
    target_ = nullptr;
  }

 private:
  mutable std::mutex mutex_;  // Guards target_; held across each forwarded call.
  LogSink* target_;
};

}  // namespace qi::workers::detail
