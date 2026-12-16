#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace qi::workers {

enum class OperationStatus : std::uint8_t {
  kQueued,
  kRunning,
  kSucceeded,
  kFailed,    // The task threw; failure() holds what it threw.
  kCanceled,  // Stopped before it ran, or returned after a stop request.
  kRefused,   // Submitted after shutdown began; never queued.
};

namespace detail {
struct Operation;
}  // namespace detail

// A submitted task, shared by the submitter and the thread that runs it. Read from any thread.
class OperationHandle {
 public:
  explicit OperationHandle(std::shared_ptr<detail::Operation> operation) noexcept;

  // Requests a stop through the task's std::stop_token; a queued task never runs, except
  // Workers::DedicatedUntilRelease's.
  void Cancel() const noexcept;
  [[nodiscard]] OperationStatus status() const noexcept;
  // What the task threw, once status() is kFailed.
  [[nodiscard]] std::optional<std::wstring> failure() const;
  [[nodiscard]] const std::wstring& name() const noexcept;

 private:
  std::shared_ptr<detail::Operation> operation_;
};

}  // namespace qi::workers
