#pragma once

#include <condition_variable>
#include <cstddef>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

// Account names by SID, for the User column (`qi-sid`) and token handle names (`qi-token-sid`).
// LookupAccountSidW can wait on a domain controller for longer than the shutdown's join bound and
// cannot be canceled, so no snapshot or search calls it: Find queues an unknown SID and returns
// nullopt, WaitFor waits for it, and Run, the loop of an abandonable thread
// (Workers::DedicatedAbandonable), looks the queue up. A name or a failure is kept for the process
// life.
//
// Thread-safe; mutex_ is never held across a lookup.
class AccountNames {
 public:
  explicit AccountNames(AccountLookup lookup) : lookup_(std::move(lookup)) {}

  // The name of `sid`, its lookup failure, or nullopt while it is pending.
  [[nodiscard]] std::optional<Result<std::wstring>> Find(const native::UserSid& sid);
  // Find, then a wait until the name or failure of `sid` is known or `stop` is requested; nullopt
  // on stop. The lookup runs on the thread that runs Run.
  [[nodiscard]] std::optional<Result<std::wstring>> WaitFor(const native::UserSid& sid,
                                                            const std::stop_token& stop);
  [[nodiscard]] bool HasPending();
  // Looks up every queued SID, stopping between lookups when `stop` is requested (the rest stay
  // queued). A lookup that throws is stored as that SID's failure (ERROR_INTERNAL_ERROR with the
  // exception's text) and the loop goes on.
  void ResolvePending(const std::stop_token& stop);
  // Waits for queued SIDs and looks them up until `stop` is requested.
  void Run(const std::stop_token& stop);

 private:
  AccountLookup lookup_;
  std::mutex mutex_;  // Guards the members below.
  std::condition_variable_any queued_;
  std::condition_variable_any resolved_;  // Notified after each lookup.
  std::map<std::wstring, std::optional<Result<std::wstring>>> names_;  // By SID text.
  std::vector<native::UserSid> pending_;
};

}  // namespace qi::snapshot
