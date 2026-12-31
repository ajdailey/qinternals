#include "thread_registry.h"

#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <utility>

#include "task_wrapper.h"

namespace qi::workers::detail {
namespace {

constexpr std::chrono::milliseconds kRaisePeriod{50};

// Whether a thread of `group` still running at its join is left to end with the process.
[[nodiscard]] bool IsLeft(JoinGroup group) noexcept {
  return group == JoinGroup::kAbandonable || group == JoinGroup::kReleaseWork;
}

}  // namespace

ThreadEntry* ThreadRegistry::Start(std::wstring name, Body body, JoinGroup group) {
  std::list<ThreadEntry> exited;
  ThreadEntry* entry = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    if (closed_ && group != JoinGroup::kReleaseWork) {
      return nullptr;
    }
    exited = TakeExited();
    entry = &entries_.emplace_back();
    entry->name = std::move(name);
    entry->group = group;
    // A thread that can be left running keeps the registry alive until it ends.
    std::shared_ptr<ThreadRegistry> keep = IsLeft(group) ? shared_from_this() : nullptr;
    try {
      if (before_start_) {
        before_start_();
      }
      // The thread marks itself ended under mutex_, which this scope holds until thread is set.
      entry->thread = std::jthread([this, entry, body = std::move(body), token = stop_.get_token(),
                                    keep = std::move(keep)]() mutable {
        if (const Result<void> named = native::NameCurrentThread(entry->name);
            !named && log_->Enabled(LogLevel::kDebug)) {
          log_->Write(LogLevel::kDebug, kLogComponent, named.error().ToString());
        }
        body(*entry, token);
        Ended(entry);
      });
    } catch (...) {
      entries_.pop_back();  // No thread: nothing will mark the entry ended.
      throw;
    }
    entry->id = native::ThreadIdOf(entry->thread.native_handle());
  }
  return entry;  // `exited` joins threads that have already exited: each join returns at once.
}

bool ThreadRegistry::CanHold(const ThreadEntry* entry) {
  const std::unique_lock lock(mutex_, std::try_to_lock);
  return !lock || std::ranges::any_of(entries_, [entry](const ThreadEntry& candidate) {
    return &candidate == entry;
  });
}

void ThreadRegistry::Ended(ThreadEntry* entry) {
  const std::scoped_lock lock(mutex_);
  entry->ended = true;
  entry->task.clear();
}

std::list<ThreadEntry> ThreadRegistry::TakeExited() {
  std::list<ThreadEntry> exited;
  for (auto it = entries_.begin(); it != entries_.end();) {
    const auto next = std::next(it);
    if (it->ended && native::ThreadHasExited(it->thread.native_handle())) {
      exited.splice(exited.end(), entries_, it);
    }
    it = next;
  }
  return exited;
}

void ThreadRegistry::SetTask(ThreadEntry* entry, std::wstring_view task) {
  const std::scoped_lock lock(mutex_);
  entry->task.assign(task);
}

Result<std::optional<native::OwnedThreadHandle>> ThreadRegistry::Terminate(ThreadEntry* entry) {
  // A duplicate: once the thread ends, a concurrent join can join it and close its own handle.
  Result<native::OwnedThreadHandle> handle = [this, entry] {
    const std::scoped_lock lock(mutex_);
    return native::OwnedThreadHandle::Duplicate(entry->thread.native_handle());
  }();
  if (!handle) {
    return std::unexpected(handle.error());
  }
  const Result<bool> ended = native::TerminateThreadAndWait(handle->get(), kTerminateBound);
  if (!ended) {
    return std::unexpected(ended.error());
  }
  std::optional<native::OwnedThreadHandle> running;
  if (!*ended) {
    running = *std::move(handle);
  }
  std::list<ThreadEntry> removed;
  const std::scoped_lock lock(mutex_);
  // A join running meanwhile sees the handle signaled and can have joined and freed the entry.
  const auto it = std::ranges::find_if(
      entries_, [entry](const ThreadEntry& candidate) { return &candidate == entry; });
  if (it == entries_.end()) {
    return running;
  }
  it->ended = true;
  if (running) {
    it->thread.detach();
  }
  removed.splice(removed.end(), entries_, it);
  return running;  // `removed` joins an ended thread, which returns at once.
}

bool ThreadRegistry::IsRegistered(std::uint32_t thread_id) {
  const std::scoped_lock lock(mutex_);
  return std::ranges::any_of(entries_, [thread_id](const ThreadEntry& entry) {
    return !entry.ended && entry.id == thread_id;
  });
}

void ThreadRegistry::Close() {
  const std::scoped_lock lock(mutex_);
  closed_ = true;
}

void ThreadRegistry::Raise(std::vector<Waited>& waited) {
  for (Waited& item : waited) {
    if (!item.handle || native::ThreadHasExited(item.handle->get())) {
      continue;
    }
    if (const Result<void> raised = raise_(item.handle->get());
        !raised && !std::exchange(item.raise_failed, true) && log_->Enabled(LogLevel::kDebug)) {
      log_->Write(LogLevel::kDebug, kLogComponent,
                  std::format(L"{}: {}", item.name, raised.error().ToString()));
    }
  }
}

std::vector<Survivor> ThreadRegistry::JoinUntil(std::chrono::steady_clock::time_point deadline,
                                                JoinGroup group) {
  std::vector<Waited> waited;
  {
    const std::scoped_lock lock(mutex_);
    for (ThreadEntry& entry : entries_) {
      if (entry.group != group) {
        continue;
      }
      waited.push_back(
          {.entry = &entry,
           .name = entry.name,
           .handle = native::OwnedThreadHandle::Duplicate(entry.thread.native_handle())});
    }
  }
  // Waits on the handles: a thread past its body can still be in DLL_THREAD_DETACH, blocked on
  // the loader lock, and joining it would not return.
  for (bool waiting = !waited.empty(); waiting;) {
    if (!IsLeft(group)) {
      Raise(waited);
    }
    const auto until = std::min(deadline, std::chrono::steady_clock::now() + kRaisePeriod);
    waiting = false;
    for (Waited& item : waited) {
      if (item.handle && !item.exited && !item.removed) {
        item.exited = item.handle->WaitForExitUntil(until);
        item.removed = !item.exited && !CanHold(item.entry);
        waiting = waiting || !(item.exited || item.removed);
      }
    }
    waiting = waiting && until < deadline;
  }
  std::list<ThreadEntry> joined;
  std::vector<Survivor> survivors;
  {
    const std::scoped_lock lock(mutex_);
    for (Waited& item : waited) {
      const auto it = std::ranges::find_if(
          entries_, [&item](const ThreadEntry& entry) { return &entry == item.entry; });
      if (it == entries_.end()) {
        continue;  // Terminated meanwhile.
      }
      if (item.exited) {
        joined.splice(joined.end(), entries_, it);
        continue;
      }
      if (IsLeft(group) && it->thread.joinable()) {
        it->thread.detach();  // No later join or destructor waits on it.
      }
      survivors.push_back(
          {.name = it->name,
           .task = it->task,
           .handle = item.handle ? std::optional(std::move(*item.handle)) : std::nullopt});
    }
  }
  return survivors;  // `joined` holds exited threads only: each join returns at once.
}

}  // namespace qi::workers::detail
