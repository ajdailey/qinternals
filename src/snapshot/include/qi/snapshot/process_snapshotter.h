#pragma once

#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/processes.h"
#include "qi/snapshot/account_names.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

// Takes process snapshots: the process list, the Interrupts row from the processor counters,
// parents, deltas against the previous snapshot, and the requested columns through the handle
// cache. Take runs one call at a time (the ambient task). ResolveAccounts and RunAccountLookups
// may run beside it; ReleaseHandles runs after the last Take (shutdown step 5, after the step-3
// join), since a Take still running reopens what it closes.
class ProcessSnapshotter {
 public:
  ProcessSnapshotter(std::unique_ptr<ProcessList> processes,
                     std::unique_ptr<ProcessorSource> processors,
                     std::unique_ptr<ProcessOpener> opener, AccountLookup lookup,
                     std::unique_ptr<GuiResources> gui, std::unique_ptr<ServiceList> services);

  // Fails with the process list's error, or ERROR_CANCELLED when `stop` is requested. Without
  // the processor counters the snapshot has no Interrupts row.
  [[nodiscard]] Result<std::shared_ptr<const ProcessSnapshot>> Take(ColumnSet columns,
                                                                    const std::stop_token& stop);
  // Looks up the account names Take queued so far (AccountNames::ResolvePending).
  void ResolveAccounts(const std::stop_token& stop) { accounts_.ResolvePending(stop); }
  // The `qi-sid` thread's loop (AccountNames::Run): looks queued names up until `stop`.
  void RunAccountLookups(const std::stop_token& stop) { accounts_.Run(stop); }
  [[nodiscard]] bool AccountsPending() { return accounts_.HasPending(); }
  // Closes every cached process handle: shutdown step 5.
  void ReleaseHandles() { handles_.Clear(); }
  [[nodiscard]] std::size_t cached_handles() { return handles_.size(); }
  // True while the cache has an entry (a handle or a recorded failure) for `key`.
  [[nodiscard]] bool holds(const ProcessKey& key) { return handles_.Contains(key); }

 private:
  // What a process keeps for its life, read once per key on the first request.
  struct Kept {
    std::optional<Result<native::UserSid>> sid;
    std::optional<Result<std::wstring>> image_path;
    std::optional<Result<std::wstring>> package;
    std::optional<Result<native::ProtectionLevel>> protection;
  };

  // Fills `services` of every process and System from one read of the services.
  void FillServices(std::vector<ProcessRow>& rows);
  // Fills the requested columns of `row`, but kServices, through the cached handle.
  void FillColumns(ProcessRow& row, ColumnSet columns);
  [[nodiscard]] Result<UserAccount> User(OpenedProcess& process, Kept& kept);

  std::unique_ptr<ProcessList> processes_;
  std::unique_ptr<ProcessorSource> processors_;
  ProcessHandleCache handles_;
  AccountNames accounts_;
  std::unique_ptr<GuiResources> gui_;
  std::unique_ptr<ServiceList> services_;
  // Take's state between calls; only Take touches it.
  std::shared_ptr<const ProcessSnapshot> previous_;
  std::optional<native::SystemTimes> previous_times_;
  std::map<ProcessKey, Kept> kept_;
};

}  // namespace qi::snapshot
