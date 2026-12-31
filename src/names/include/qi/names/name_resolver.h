#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/names/handle_name.h"
#include "qi/names/name_sources.h"
#include "qi/names/type_table.h"
#include "qi/native/handles.h"
#include "qi/native/processes.h"

namespace qi::names {

// One handle of a snapshot to name.
struct HandleRef {
  ProcessKey process;  // create_time 0 when the process list gave none (Toolhelp32).
  bool listed = true;  // The snapshot's process list holds the holder's PID.
  std::uint64_t handle = 0;
  std::uint16_t type_index = 0;
  std::uint64_t object = 0;  // Its object's address; 0 when withheld.
};

// A name and the handle it was read from: while it is open, the object stays at its address.
struct HeldName {
  HandleName name;
  std::optional<native::DuplicatedHandle> handle;
};

// The image name of a process by PID, for the names of process and thread handles; empty when
// unknown.
using ProcessNameOf = std::function<std::wstring(std::uint32_t pid)>;

// "DOMAIN\user" for a token's user, waited for until `stop`; nullopt when the lookup failed or
// `stop` came first, and the token is named by its SID. The lookup itself runs on an abandonable
// thread (LookupAccountSidW can wait on a domain controller past the shutdown's join bound).
using AccountNameOf = std::function<std::optional<std::wstring>(const native::UserSid& sid,
                                                                const std::stop_token& stop)>;

// Names the handles of one snapshot. Opens each holder once with PROCESS_DUP_HANDLE, checked
// against the snapshot's create time when it has one (a holder the process list lacked is refused
// as exited, without an open), duplicates the
// handle into this process with the access its type needs, checks the object's type against the
// snapshot's (a mismatch is a handle closed and its value reused), and names it by type:
//
// | Type | Name | Through |
// |---|---|---|
// | Key | Full NT name | KeyNameQuery |
// | Process | `image(pid)` | GetProcessId |
// | Thread | `image(pid): tid` | GetProcessIdOfThread, GetThreadId |
// | Token | `DOMAIN\user:<logon id>`, the SID when the account lookup fails | TokenUser,
// TokenStatistics | | Any other | NT name; empty for an unnamed object | NameQuery (the terminable
// worker) |
//
// An object whose name query was given up is not queried again through another handle.
//
// A reuse of the handle value by an object of the same type is not detected: ResolveHeld gives the
// duplicate, whose own object a caller can look up. Used by one thread at
// a time; the sources' worker outlives it.
class NameResolver {
 public:
  // Reads the type table; types_error() holds a failure, after which every type is unknown and
  // named through the NameQuery.
  NameResolver(NameSources sources, ProcessNameOf process_name, AccountNameOf account_name);

  [[nodiscard]] const TypeTable& types() const noexcept { return types_; }
  [[nodiscard]] const std::optional<Error>& types_error() const noexcept { return types_error_; }

  // Never blocks past the name query's deadline, or past `stop` on an account name. With `stop`
  // requested, a handle not yet queried fails with ERROR_CANCELLED.
  [[nodiscard]] HandleName Resolve(const HandleRef& ref, const std::stop_token& stop);
  // The same, with the duplicate the name was read from, null when there was none.
  [[nodiscard]] HeldName ResolveHeld(const HandleRef& ref, const std::stop_token& stop);

 private:
  // A holder opened for duplication, or why it could not be.
  struct Holder {
    std::optional<native::ProcessHandle> process;
    HandleName refusal;
  };

  // The name of the object `copy` refers to, listed with `type`.
  [[nodiscard]] HandleName NameOf(const native::DuplicatedHandle& copy, std::wstring_view type,
                                  const std::stop_token& stop);
  [[nodiscard]] const Holder& HolderOf(const ProcessKey& key, bool listed);
  [[nodiscard]] HandleName RefusedDuplicate(const Holder& holder, const Error& error) const;
  [[nodiscard]] std::wstring ProcessLabel(std::uint32_t pid) const;
  [[nodiscard]] HandleName TokenName(void* token, const std::stop_token& stop);

  NameSources sources_;
  ProcessNameOf process_name_;
  AccountNameOf account_name_;
  TypeTable types_;
  std::optional<Error> types_error_;
  std::map<ProcessKey, Holder> holders_;
  std::set<std::uint64_t> pending_;  // The objects whose name query was given up.
};

}  // namespace qi::names
