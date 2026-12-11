#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/log_sink.h"
#include "qi/native/threads.h"

namespace qi::workers::detail {

// Which join waits for a thread.
enum class JoinGroup : std::uint8_t {
  kStep3,         // The step-3 join.
  kUntilRelease,  // The join after step 5 (the log writer); past its bound, exit code 70.
  kAbandonable,   // The join after step 5; a thread still running is detached and left to end
                  // with the process.
};

// One thread Workers started.
struct ThreadEntry {
  std::wstring name;
  std::wstring task;  // The task it runs now, for the join-expiry report.
  std::jthread thread;
  std::uint32_t id = 0;
  bool ended = false;  // Its body returned (the thread can still be exiting), or terminated.
  JoinGroup group = JoinGroup::kStep3;
};

// A thread that had not exited when the join bound passed; never joined.
struct Survivor {
  std::wstring name;
  std::wstring task;
  std::optional<native::OwnedThreadHandle> handle;  // Empty when it could not be duplicated.
};

// Every thread Workers starts: named, given the stop token, counted until it ends, and joined.
// Lock order: a caller's lock (Pool, TerminableWorker, Timer), then mutex_. Workers owns it through
// a shared_ptr: a kAbandonable thread holds a reference too, so a thread left running after the
// shutdown still finds the registry when it ends.
class ThreadRegistry : public std::enable_shared_from_this<ThreadRegistry> {
 public:
  using Body = std::move_only_function<void(ThreadEntry& self, std::stop_token stop)>;

  // `log` takes the thread-naming failures; a kAbandonable thread can use it after Workers is
  // gone, so it is shared. `before_start` is Config::before_thread_start.
  ThreadRegistry(std::shared_ptr<LogSink> log, std::function<void()> before_start)
      : log_(std::move(log)), before_start_(std::move(before_start)) {}
  ThreadRegistry(const ThreadRegistry&) = delete;
  ThreadRegistry& operator=(const ThreadRegistry&) = delete;
  ThreadRegistry(ThreadRegistry&&) = delete;
  ThreadRegistry& operator=(ThreadRegistry&&) = delete;
  ~ThreadRegistry() = default;

  // Starts `body` on a thread named `name`; null once Close ran. Joins threads that have exited
  // (handle signaled), so no join waits. kAbandonable needs the registry in a shared_ptr.
  [[nodiscard]] ThreadEntry* Start(std::wstring name, Body body,
                                   JoinGroup group = JoinGroup::kStep3);
  void SetTask(ThreadEntry* entry, std::wstring_view task);
  // TerminateThreadAndWait on a duplicate of the thread's handle, then the entry is joined and
  // removed unless a join took it meanwhile.
  [[nodiscard]] Result<void> Terminate(ThreadEntry* entry);
  [[nodiscard]] bool IsRegistered(std::uint32_t thread_id);

  [[nodiscard]] std::stop_token token() const noexcept { return stop_.get_token(); }
  // Refuses new threads.
  void Close();
  void RequestStop() noexcept { stop_.request_stop(); }
  // Waits on the handles of `group`'s threads until `deadline`, joins the threads that exited,
  // and returns the rest. A kAbandonable survivor is detached: its entry stays until it ends.
  [[nodiscard]] std::vector<Survivor> JoinUntil(std::chrono::steady_clock::time_point deadline,
                                                JoinGroup group = JoinGroup::kStep3);

 private:
  void Ended(ThreadEntry* entry);
  // Removes entries whose thread has exited, with mutex_ held; the caller joins them after
  // releasing it.
  [[nodiscard]] std::list<ThreadEntry> TakeExited();

  std::shared_ptr<LogSink> log_;
  std::function<void()> before_start_;
  std::stop_source stop_;
  std::mutex mutex_;
  std::list<ThreadEntry> entries_;
  bool closed_ = false;
};

}  // namespace qi::workers::detail
