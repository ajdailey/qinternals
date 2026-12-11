#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/processes.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

// One process handle per ProcessKey, opened with PROCESS_QUERY_LIMITED_INFORMATION on first
// need (PROCESS_VM_READ added only when a caller asks for it) and kept until the key leaves the
// process list. An open is checked against the key's create time, so a PID reused by a new
// process is never read through the old key. A failed open (access denied, a protected process,
// a reused PID) is recorded once per key and access and not retried; the error is returned on
// every later Get.
//
// OpenByPid serves a process list with no create times (Toolhelp32): the key comes from the
// open.
//
// Thread-safe. mutex_ is held only to find, insert or erase entries: the open runs outside it,
// and a caller keeps its shared_ptr while it queries, so Retain and Clear never close a handle
// in use.
class ProcessHandleCache {
 public:
  explicit ProcessHandleCache(std::unique_ptr<ProcessOpener> opener) : opener_(std::move(opener)) {}

  [[nodiscard]] Result<std::shared_ptr<OpenedProcess>> Get(const ProcessKey& key,
                                                           native::ProcessAccess access);

  struct Opened {
    ProcessKey key;
    std::shared_ptr<OpenedProcess> process;
    bool held = false;  // From an entry that held the handle before this call.
  };
  // The open process of `pid` and its key: an entry of `pid` that holds a handle (held; a held
  // handle keeps its PID from reuse), or a new PROCESS_QUERY_LIMITED_INFORMATION open keyed by the
  // create time it reads, kept as Get keeps one. A failed open is not recorded, since no key names
  // it: the next call opens again.
  [[nodiscard]] Result<Opened> OpenByPid(std::uint32_t pid);
  // Drops every entry whose key is not in `live` (sorted).
  void Retain(std::span<const ProcessKey> live);
  // Drops every entry: shutdown step 5.
  void Clear();
  [[nodiscard]] std::size_t size();
  [[nodiscard]] bool Contains(const ProcessKey& key);

 private:
  struct Entry {
    native::ProcessAccess access = native::ProcessAccess::kQueryLimited;
    std::shared_ptr<OpenedProcess> process;  // Null after a failed open.
    std::optional<Error> limited_failure;    // The recorded failure, per access.
    std::optional<Error> vm_read_failure;
  };

  std::unique_ptr<ProcessOpener> opener_;
  std::mutex mutex_;  // Guards entries_.
  std::map<ProcessKey, Entry> entries_;
};

}  // namespace qi::snapshot
