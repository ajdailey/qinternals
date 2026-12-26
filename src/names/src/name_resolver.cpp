#include "qi/names/name_resolver.h"

#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "qi/native/handles.h"
#include "qi/native/processes.h"

namespace qi::names {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;       // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorInvalidHandle = 6;      // ERROR_INVALID_HANDLE
constexpr std::uint32_t kErrorNotSupported = 50;      // ERROR_NOT_SUPPORTED
constexpr std::uint32_t kErrorInvalidParameter = 87;  // ERROR_INVALID_PARAMETER: no such process.
constexpr std::uint32_t kErrorCancelled = 1223;       // ERROR_CANCELLED

[[nodiscard]] HandleName Reason(NameReason reason) {
  return HandleName{.name = {}, .reason = reason, .detail = {}};
}

[[nodiscard]] HandleName Named(std::wstring name) {
  return HandleName{.name = std::move(name), .reason = NameReason::kNone, .detail = {}};
}

[[nodiscard]] native::DuplicateAccess AccessFor(std::wstring_view type) {
  if (type == kKeyType) {
    return native::DuplicateAccess::kSame;
  }
  if (type == kProcessType) {
    return native::DuplicateAccess::kQueryProcess;
  }
  if (type == kThreadType) {
    return native::DuplicateAccess::kQueryThread;
  }
  if (type == kTokenType) {
    return native::DuplicateAccess::kQueryToken;
  }
  return native::DuplicateAccess::kNone;
}

// Whether `process` has exited: an exited process keeps its object while a handle holds it.
[[nodiscard]] bool HasExited(const native::ProcessHandle& process) {
  const Result<native::ProcessTimes> times = process.Times();
  return times && times->exit != 0;
}

}  // namespace

NameResolver::NameResolver(NameSources sources, ProcessNameOf process_name,
                           AccountNameOf account_name)
    : sources_(std::move(sources)),
      process_name_(std::move(process_name)),
      account_name_(std::move(account_name)) {
  Result<std::vector<native::ObjectType>> types = sources_.types->Read();
  if (types) {
    types_ = TypeTable(*types);
  } else {
    types_error_ = types.error();
  }
}

const NameResolver::Holder& NameResolver::HolderOf(const ProcessKey& key, bool listed) {
  if (const auto found = holders_.find(key); found != holders_.end()) {
    return found->second;
  }
  Holder holder;
  if (!listed) {
    // The holder exited between the handle table and the process list: its PID may be reused.
    holder.refusal = Reason(NameReason::kProcessExited);
    return holders_.emplace(key, std::move(holder)).first->second;
  }
  Result<native::ProcessHandle> opened =
      native::ProcessHandle::Open(key.pid, native::ProcessAccess::kDuplicateHandles);
  if (opened) {
    const Result<native::ProcessTimes> times = opened->Times();
    // Without a create time from the list (Toolhelp32), the open's own is taken as the holder's.
    if (key.create_time != 0 && (!times || times->create != key.create_time)) {
      // The PID names a newer process: the snapshot's holder exited.
      holder.refusal = Reason(NameReason::kProcessExited);
    } else {
      holder.process = *std::move(opened);
    }
  } else if (opened.error().code() == kErrorInvalidParameter) {
    holder.refusal = Reason(NameReason::kProcessExited);
  } else if (opened.error().code() == kErrorAccessDenied) {
    const Result<native::ProcessHandle> limited =
        native::ProcessHandle::Open(key.pid, native::ProcessAccess::kQueryLimited);
    const Result<native::ProtectionLevel> level =
        limited ? limited->Protection() : std::unexpected(limited.error());
    holder.refusal =
        Reason(level && *level != native::ProtectionLevel::kNone ? NameReason::kProtected
                                                                 : NameReason::kAccessDenied);
  } else {
    holder.refusal = FailedName(opened.error());
  }
  return holders_.emplace(key, std::move(holder)).first->second;
}

HandleName NameResolver::RefusedDuplicate(const Holder& holder, const Error& error) const {
  if (holder.process && HasExited(*holder.process)) {
    return Reason(NameReason::kProcessExited);
  }
  switch (error.code()) {
    case kErrorInvalidHandle:
      return Reason(NameReason::kHandleClosed);
    case kErrorNotSupported:
      return Reason(NameReason::kNotDuplicable);
    case kErrorAccessDenied:
      return Reason(NameReason::kAccessDenied);
    default:
      return FailedName(error);
  }
}

std::wstring NameResolver::ProcessLabel(std::uint32_t pid) const {
  return std::format(L"{}({})", process_name_ ? process_name_(pid) : std::wstring(), pid);
}

HandleName NameResolver::TokenName(void* token, const std::stop_token& stop) {
  const Result<native::TokenIdentity> identity = native::TokenIdentityOfHandle(token);
  if (!identity) {
    return FailedName(identity.error());
  }
  const std::optional<std::wstring> account =
      account_name_ ? account_name_(identity->user, stop) : std::nullopt;
  return Named(std::format(L"{}:{:x}", account.value_or(identity->user.text), identity->logon_id));
}

HandleName NameResolver::Resolve(const HandleRef& ref, const std::stop_token& stop) {
  return ResolveHeld(ref, stop).name;
}

HeldName NameResolver::ResolveHeld(const HandleRef& ref, const std::stop_token& stop) {
  if (stop.stop_requested()) {
    return {.name = FailedName(Error::Win32(kErrorCancelled, L"name query canceled")),
            .handle = std::nullopt};
  }
  if (pending_.contains(ref.object)) {
    return {.name = Reason(NameReason::kPendingIo), .handle = std::nullopt};
  }
  const Holder& holder = HolderOf(ref.process, ref.listed);
  if (!holder.process) {
    return {.name = holder.refusal, .handle = std::nullopt};
  }
  const std::wstring_view type = types_.Name(ref.type_index);
  Result<native::DuplicatedHandle> copy =
      native::DuplicatedHandle::Duplicate(*holder.process, ref.handle, AccessFor(type));
  if (!copy) {
    return {.name = RefusedDuplicate(holder, copy.error()), .handle = std::nullopt};
  }
  HandleName name = NameOf(*copy, type, stop);
  if (name.reason == NameReason::kPendingIo && ref.object != 0) {
    pending_.insert(ref.object);
  }
  return {.name = std::move(name), .handle = *std::move(copy)};
}

HandleName NameResolver::NameOf(const native::DuplicatedHandle& copy, std::wstring_view type,
                                const std::stop_token& stop) {
  if (!type.empty()) {
    const Result<std::wstring> now = native::QueryObjectTypeName(copy.get());
    if (now && *now != type) {
      return Reason(NameReason::kHandleClosed);  // Closed, and the value reused.
    }
  }
  if (type == kKeyType) {
    return sources_.keys->Query(copy.get());
  }
  if (type == kProcessType) {
    const Result<std::uint32_t> pid = native::ProcessIdOfHandle(copy.get());
    return pid ? Named(ProcessLabel(*pid)) : FailedName(pid.error());
  }
  if (type == kThreadType) {
    const Result<native::ThreadIdentity> ids = native::ThreadIdentityOfHandle(copy.get());
    return ids ? Named(std::format(L"{}: {}", ProcessLabel(ids->pid), ids->tid))
               : FailedName(ids.error());
  }
  if (type == kTokenType) {
    return TokenName(copy.get(), stop);
  }
  return sources_.names->Query(copy.get());
}

}  // namespace qi::names
