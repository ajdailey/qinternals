#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <stop_token>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/system_calls.h"
#include "qi/workers/terminable.h"

namespace qi::workers {

// Reads of other processes' memory: such a read waits for a page as long as the page's provider
// does not answer.
class ProcessReads {
 public:
  using Read = std::move_only_function<void(const native::SystemCalls&)>;

  ProcessReads() = default;
  ProcessReads(const ProcessReads&) = delete;
  ProcessReads& operator=(const ProcessReads&) = delete;
  ProcessReads(ProcessReads&&) = delete;
  ProcessReads& operator=(ProcessReads&&) = delete;
  virtual ~ProcessReads() = default;

  // Runs `read`, which makes its system calls through the SystemCalls it is given and keeps its
  // result in what it captured. Fails, and that result must not be used, with ERROR_TIMEOUT when a
  // system call was given up or the process rests, and with ERROR_CANCELLED once `stop` is
  // requested before it began or at the shutdown; WasGivenUp holds for each failure. No more calls
  // are made after a later request or once they took TerminableWorker::kMostStepTime: `read` ends
  // with their error, and this succeeds.
  [[nodiscard]] virtual Result<void> Run(const ProcessKey& process, Read read,
                                         const std::stop_token& stop) = 0;
};

// Whether `error` is that of a read given up or not made, which says nothing about the memory.
[[nodiscard]] bool WasGivenUp(const Error& error) noexcept;

// On one terminable thread, one after another. A process that held a read up is not read again for
// kRest, so it holds up one read, not each refresh. Thread-safe. The worker lives as long as its
// Workers, which stops every token before it ends.
class BoundedProcessReads final : public ProcessReads {
 public:
  // For one system call. A page that comes from a busy disk takes some 10 ms.
  static constexpr std::chrono::milliseconds kDeadline{1000};
  static constexpr std::chrono::seconds kRest{60};
  // The processes that rest at a time; at more, the one nearest its end is read again.
  static constexpr std::size_t kMostResting = 1024;

  explicit BoundedProcessReads(TerminableWorker& worker,
                               std::chrono::steady_clock::duration rest = kRest,
                               std::size_t most_resting = kMostResting)
      : worker_(&worker), rest_(rest), most_resting_(most_resting) {}

  [[nodiscard]] Result<void> Run(const ProcessKey& process, Read read,
                                 const std::stop_token& stop) override;

 private:
  [[nodiscard]] bool Rests(const ProcessKey& process);
  void Rest(const ProcessKey& process);

  TerminableWorker* worker_;
  std::chrono::steady_clock::duration rest_;
  std::size_t most_resting_;
  std::mutex mutex_;
  std::map<ProcessKey, std::chrono::steady_clock::time_point> resting_;  // Until when.
};

// On the calling thread, without a deadline: for reads of this process and of a child it made.
class DirectProcessReads final : public ProcessReads {
 public:
  [[nodiscard]] Result<void> Run(const ProcessKey& process, Read read,
                                 const std::stop_token& stop) override;
};

}  // namespace qi::workers
