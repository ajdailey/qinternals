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

// Account names by SID for the User column. LookupAccountSidW can wait on a domain controller
// for longer than the shutdown's join bound and cannot be canceled, so the process snapshot never
// calls it: Find queues an unknown SID and returns nullopt, and Run, the loop of the `qi-sid`
// thread (Workers::DedicatedAbandonable), looks the queue up. A name or a failure is kept for the
// process life.
//
// Thread-safe; mutex_ is never held across a lookup.
class AccountNames {
 public:
  explicit AccountNames(AccountLookup lookup) : lookup_(std::move(lookup)) {}

  // The name of `sid`, its lookup failure, or nullopt while it is pending.
  [[nodiscard]] std::optional<Result<std::wstring>> Find(const native::UserSid& sid);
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
  std::map<std::wstring, std::optional<Result<std::wstring>>> names_;  // By SID text.
  std::vector<native::UserSid> pending_;
};

}  // namespace qi::snapshot
