#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stop_token>
#include <string>
#include <thread>

namespace qi::test_main {

// The exit code of a test process the watchdog ended.
inline constexpr std::uint32_t kHangExitCode = 71;

// Ends a test process whose current test runs past a limit: prints the test's name and every
// other thread's stack to stderr, then TerminateProcess with kHangExitCode, so a test blocked in
// a system call ends the run with its stacks instead of at the runner's timeout. Its thread is
// named test-hang-watchdog, outside the qi- names the lifecycle tests count, before the
// constructor returns.
class HangWatchdog {
 public:
  explicit HangWatchdog(std::chrono::seconds limit);
  HangWatchdog(const HangWatchdog&) = delete;
  HangWatchdog& operator=(const HangWatchdog&) = delete;
  HangWatchdog(HangWatchdog&&) = delete;
  HangWatchdog& operator=(HangWatchdog&&) = delete;
  ~HangWatchdog();

  // Starts the limit for test `name`.
  void Arm(std::string name);
  void Disarm();

 private:
  void Run(const std::stop_token& stop);
  [[noreturn]] void Expire(const std::string& name) const;

  std::chrono::seconds limit_;
  std::mutex mutex_;
  std::condition_variable_any changed_;
  std::optional<std::string> test_;
  std::chrono::steady_clock::time_point deadline_;
  std::uint64_t arms_ = 0;          // Counts Arm and Disarm calls.
  std::binary_semaphore named_{0};  // Released once the thread has its name.
  std::jthread thread_;             // Last: starts after the members it reads.
};

}  // namespace qi::test_main
