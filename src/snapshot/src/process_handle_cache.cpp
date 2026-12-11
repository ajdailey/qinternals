#include "qi/snapshot/process_handle_cache.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER, as OpenProcess

[[nodiscard]] bool Covers(native::ProcessAccess held, native::ProcessAccess wanted) noexcept {
  return held == wanted || held == native::ProcessAccess::kQueryLimitedAndVmRead;
}

}  // namespace

Result<std::shared_ptr<OpenedProcess>> ProcessHandleCache::Get(const ProcessKey& key,
                                                               native::ProcessAccess access) {
  const bool vm_read = access == native::ProcessAccess::kQueryLimitedAndVmRead;
  {
    const std::scoped_lock lock(mutex_);
    if (const auto found = entries_.find(key); found != entries_.end()) {
      const Entry& entry = found->second;
      if (entry.process && Covers(entry.access, access)) {
        return entry.process;
      }
      const std::optional<Error>& failure = vm_read ? entry.vm_read_failure : entry.limited_failure;
      if (failure) {
        return std::unexpected(*failure);
      }
    }
  }
  // Open outside the lock, then check that the PID still names this key's process.
  Result<std::shared_ptr<OpenedProcess>> opened = [&]() -> Result<std::shared_ptr<OpenedProcess>> {
    Result<std::unique_ptr<OpenedProcess>> process = opener_->Open(key.pid, access);
    if (!process) {
      return std::unexpected(process.error());
    }
    const Result<std::uint64_t> created = (*process)->CreateTime();
    if (!created) {
      return std::unexpected(created.error());
    }
    if (*created != key.create_time) {
      return std::unexpected(Error::Win32(
          kErrorInvalidParameter,
          std::format(L"OpenProcess({}): the PID now names a process created at {}, not {}",
                      key.pid, *created, key.create_time)));
    }
    return std::shared_ptr<OpenedProcess>(std::move(*process));
  }();
  // A handle this open replaces (an upgrade to PROCESS_VM_READ) closes after the lock.
  std::shared_ptr<OpenedProcess> replaced;
  const std::scoped_lock lock(mutex_);
  Entry& entry = entries_[key];
  if (entry.process && Covers(entry.access, access)) {
    return entry.process;  // Another caller opened it meanwhile.
  }
  if (!opened) {
    (vm_read ? entry.vm_read_failure : entry.limited_failure) = opened.error();
    return std::unexpected(opened.error());
  }
  replaced = std::exchange(entry.process, *opened);
  entry.access = access;
  return entry.process;
}

Result<ProcessHandleCache::Opened> ProcessHandleCache::OpenByPid(std::uint32_t pid) {
  {
    const std::scoped_lock lock(mutex_);
    for (auto it = entries_.lower_bound(ProcessKey{.pid = pid, .create_time = 0});
         it != entries_.end() && it->first.pid == pid; ++it) {
      if (it->second.process) {
        return Opened{.key = it->first, .process = it->second.process, .held = true};
      }
    }
  }
  Result<std::unique_ptr<OpenedProcess>> process =
      opener_->Open(pid, native::ProcessAccess::kQueryLimited);
  if (!process) {
    return std::unexpected(process.error());
  }
  const Result<std::uint64_t> created = (*process)->CreateTime();
  if (!created) {
    return std::unexpected(created.error());
  }
  const ProcessKey key{.pid = pid, .create_time = *created};
  // An open that lost a race with another caller's closes after the lock.
  std::shared_ptr<OpenedProcess> opened(std::move(*process));
  const std::scoped_lock lock(mutex_);
  Entry& entry = entries_[key];
  if (!entry.process) {
    entry.process = std::exchange(opened, nullptr);
    entry.access = native::ProcessAccess::kQueryLimited;
    entry.limited_failure.reset();
  }
  return Opened{.key = key, .process = entry.process, .held = false};
}

void ProcessHandleCache::Retain(std::span<const ProcessKey> live) {
  std::vector<std::shared_ptr<OpenedProcess>> released;
  {
    const std::scoped_lock lock(mutex_);
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (std::ranges::binary_search(live, it->first)) {
        ++it;
        continue;
      }
      released.push_back(std::move(it->second.process));
      it = entries_.erase(it);
    }
  }
  // `released` closes the handles here, outside the lock.
}

void ProcessHandleCache::Clear() {
  std::map<ProcessKey, Entry> released;
  {
    const std::scoped_lock lock(mutex_);
    released.swap(entries_);
  }
}

std::size_t ProcessHandleCache::size() {
  const std::scoped_lock lock(mutex_);
  return entries_.size();
}

bool ProcessHandleCache::Contains(const ProcessKey& key) {
  const std::scoped_lock lock(mutex_);
  return entries_.contains(key);
}

}  // namespace qi::snapshot
