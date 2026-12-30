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

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/native/threads.h"

namespace qi::workers::detail {

// Which join waits for a thread.
enum class JoinGroup : std::uint8_t {
  kStep3,         // The step-3 join.
  kUntilRelease,  // The join after step 5 (the log writer); past its bound, exit code 70.
  kAbandonable,   // The join after step 5; a thread still running is detached and left to end
                  // with the process.
  kReleaseWork,   // Starts also after Close, at step 5, and is waited for there; past the bound
                  // detached and left as a kAbandonable one.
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
// a shared_ptr: a kAbandonable or kReleaseWork thread holds a reference too, so a thread left
// running after the shutdown still finds the registry when it ends.
class ThreadRegistry : public std::enable_shared_from_this<ThreadRegistry> {
 public:
  using Body = std::move_only_function<void(ThreadEntry& self, std::stop_token stop)>;
  using RaisePriority = std::function<Result<void>(native::ThreadHandle thread)>;

  // `log` takes the thread-naming failures; a thread left running can use it after Workers is
  // gone, so it is shared. `before_start` is Config::before_thread_start, and `raise`
  // Config::raise_priority.
  ThreadRegistry(std::shared_ptr<LogSink> log, std::function<void()> before_start,
                 RaisePriority raise)
      : log_(std::move(log)), before_start_(std::move(before_start)), raise_(std::move(raise)) {}
  ThreadRegistry(const ThreadRegistry&) = delete;
  ThreadRegistry& operator=(const ThreadRegistry&) = delete;
  ThreadRegistry(ThreadRegistry&&) = delete;
  ThreadRegistry& operator=(ThreadRegistry&&) = delete;
  ~ThreadRegistry() = default;

  // Starts `body` on a thread named `name`; null once Close ran, but for kReleaseWork. Joins
  // threads that have exited (handle signaled), so no join waits. kAbandonable and kReleaseWork
  // need the registry in a shared_ptr.
  [[nodiscard]] ThreadEntry* Start(std::wstring name, Body body,
                                   JoinGroup group = JoinGroup::kStep3);
  void SetTask(ThreadEntry* entry, std::wstring_view task);
  // How long Terminate waits for the thread to end.
  static constexpr std::chrono::milliseconds kTerminateBound{250};
  // TerminateThreadAndWait on a duplicate of the thread's handle, then the entry is joined and
  // removed unless a join took it meanwhile. A thread still inside a kernel call at kTerminateBound
  // is detached and removed too, and its handle returned: no join waits for it.
  [[nodiscard]] Result<std::optional<native::OwnedThreadHandle>> Terminate(ThreadEntry* entry);
  [[nodiscard]] bool IsRegistered(std::uint32_t thread_id);

  [[nodiscard]] std::stop_token token() const noexcept { return stop_.get_token(); }
  // Refuses new threads, but for kReleaseWork.
  void Close();
  void RequestStop() noexcept { stop_.request_stop(); }
  // Waits on the handles of `group`'s threads until `deadline`, joins the threads that exited,
  // and returns the rest. Before the wait and every 50 ms of it, raises those still running to
  // normal priority, but for kAbandonable and kReleaseWork: one in background mode hardly runs
  // while other processes use every processor, and can enter the mode after a raise. A raise that
  // fails is one DEBUG line a thread. A survivor of those two groups is detached: its entry stays
  // until it ends.
  [[nodiscard]] std::vector<Survivor> JoinUntil(std::chrono::steady_clock::time_point deadline,
                                                JoinGroup group = JoinGroup::kStep3);

 private:
  // A thread a join waits for.
  struct Waited {
    ThreadEntry* entry;
    std::wstring name;
    // A duplicate, so a terminable worker's Terminate can close the entry's handle meanwhile.
    Result<native::OwnedThreadHandle> handle;
    bool exited = false;
    bool removed = false;  // By Terminate, with the thread still running.
    bool raise_failed = false;
  };

  void Ended(ThreadEntry* entry);
  // False only when `entry` is gone. Does not wait for mutex_: a join that waits raises no thread,
  // and the lock's holder can need the raise. This covers JoinUntil's loop alone: the lock before
  // it, IsRegistered's and Close's wait without a raise for a holder in background mode.
  [[nodiscard]] bool CanHold(const ThreadEntry* entry);
  // Without mutex_: a thread in background mode can hold it, and runs on once it is raised.
  void Raise(std::vector<Waited>& waited);
  // Removes entries whose thread has exited, with mutex_ held; the caller joins them after
  // releasing it.
  [[nodiscard]] std::list<ThreadEntry> TakeExited();

  std::shared_ptr<LogSink> log_;
  std::function<void()> before_start_;
  RaisePriority raise_;
  std::stop_source stop_;
  std::mutex mutex_;
  std::list<ThreadEntry> entries_;
  bool closed_ = false;
};

}  // namespace qi::workers::detail
