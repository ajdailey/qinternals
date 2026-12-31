#include "command_line_reads.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "qi/capture/known_process.h"

namespace qi::capture::detail {

// A read that throws ends Drain: its process is dropped and the next Ask starts another.
class CommandLineReads::Reading {
 public:
  explicit Reading(CommandLineReads& reads) noexcept : reads_(&reads) {}
  Reading(const Reading&) = delete;
  Reading& operator=(const Reading&) = delete;
  Reading(Reading&&) = delete;
  Reading& operator=(Reading&&) = delete;
  ~Reading() {
    if (answered_) {
      return;
    }
    {
      const std::scoped_lock lock(reads_->mutex_);
      reads_->draining_ = false;
      reads_->asked_.pop_front();
    }
    reads_->changed_.notify_all();
  }

  void Answer(std::uint64_t ticket, std::optional<RunningCommandLine> line) {
    {
      const std::scoped_lock lock(reads_->mutex_);
      reads_->answers_.push_back({.ticket = ticket, .line = std::move(line)});
      reads_->asked_.pop_front();
      answered_ = true;
    }
    reads_->changed_.notify_all();
  }

 private:
  CommandLineReads* reads_;
  bool answered_ = false;
};

bool CommandLineReads::Ask(std::uint64_t ticket, std::uint32_t pid) {
  bool start = false;
  {
    const std::scoped_lock lock(mutex_);
    if (asked_.size() >= kMostAsked) {
      return false;
    }
    asked_.push_back({.ticket = ticket, .pid = pid});
    start = !std::exchange(draining_, true);
  }
  if (start) {
    start_(shared_from_this());
  }
  return true;
}

std::vector<CommandLineReads::Answer> CommandLineReads::Take() {
  const std::scoped_lock lock(mutex_);
  return std::exchange(answers_, {});
}

void CommandLineReads::Drain(const std::stop_token& stop) {
  for (;;) {
    Asked next;
    {
      const std::scoped_lock lock(mutex_);
      if (asked_.empty() || stop.stop_requested()) {
        draining_ = false;  // With the look: an Ask after it starts another.
        return;
      }
      next = asked_.front();
    }
    Reading reading(*this);
    reading.Answer(next.ticket, read_(next.pid));
  }
}

void CommandLineReads::Wait(std::chrono::milliseconds bound, const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  static_cast<void>(changed_.wait_for(lock, stop, bound, [this] { return asked_.empty(); }));
}

}  // namespace qi::capture::detail
