// The handle table, object types and names behind handles.h.

#include "qi/native/handles.h"

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "nt/ntdll.h"
#include "nt/query_buffer.h"
#include "token_info.h"

namespace qi::native {
namespace {

constexpr std::size_t kTypesBuffer = std::size_t{64} << 10U;
constexpr std::size_t kKeyNameBuffer = 1024;
constexpr std::size_t kTypeNameBuffer = 512;
// OBJECT_NAME_INFORMATION: a UNICODE_STRING, then at most 0xFFFF bytes of name and a terminator.
constexpr std::size_t kObjectNameBuffer = sizeof(UNICODE_STRING) + 0x10000 + sizeof(wchar_t);
// FILE_VOLUME_NAME_INFORMATION: the length, then at most 0xFFFF bytes of device name.
constexpr std::size_t kDeviceNameBuffer = sizeof(nt::FileVolumeNameInformation) + 0x10000;
constexpr std::uint32_t kErrorProcNotFound = ERROR_PROC_NOT_FOUND;
constexpr unsigned kHighShift = 32;

[[nodiscard]] Error LastError(std::wstring operation) {
  const DWORD error = GetLastError();
  return Error::Win32(error, std::move(operation));
}

[[nodiscard]] constexpr std::size_t AlignToPointer(std::size_t size) noexcept {
  return (size + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
}

[[nodiscard]] DWORD DesiredAccess(DuplicateAccess access) noexcept {
  switch (access) {
    case DuplicateAccess::kQueryProcess:
      return PROCESS_QUERY_LIMITED_INFORMATION;
    case DuplicateAccess::kQueryThread:
      return THREAD_QUERY_LIMITED_INFORMATION;
    case DuplicateAccess::kQueryToken:
      return TOKEN_QUERY;
    case DuplicateAccess::kNone:
    case DuplicateAccess::kSame:
      break;
  }
  return 0;
}

// The largest handle table read: 6.7 million handles of 40 bytes. A busy server has some 500,000,
// and one program can open millions.
constexpr std::size_t kMostTableBytes = std::size_t{256} << 20U;

}  // namespace

Result<SystemHandleList> QuerySystemHandles(std::size_t initial_buffer) {
  const nt::NtQuerySystemInformationFn query = nt::Ntdll().query_system_information;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQuerySystemInformation"));
  }
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      initial_buffer, L"NtQuerySystemInformation(SystemExtendedHandleInformation)",
      [query](void* data, std::size_t size) {
        ULONG needed = 0;
        const NTSTATUS status =
            query(nt::kSystemExtendedHandleInformation, data, static_cast<ULONG>(size), &needed);
        return nt::QueryStatus{.status = status, .needed = needed};
      },
      kMostTableBytes);
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::optional<nt::SystemHandleInformationEx> header =
      nt::ReadAt<nt::SystemHandleInformationEx>(*buffer, 0);
  const std::size_t entries_bytes = buffer->size() - sizeof(nt::SystemHandleInformationEx);
  if (!header ||
      header->number_of_handles > entries_bytes / sizeof(nt::SystemHandleTableEntryInfoEx)) {
    return std::unexpected(Error::Win32(
        ERROR_INVALID_DATA, L"NtQuerySystemInformation(SystemExtendedHandleInformation) count"));
  }
  SystemHandleList list{.handles = {}, .buffer_bytes = buffer->size()};
  list.handles.reserve(header->number_of_handles);
  for (std::size_t i = 0; i < header->number_of_handles; ++i) {
    const std::optional<nt::SystemHandleTableEntryInfoEx> entry =
        nt::ReadAt<nt::SystemHandleTableEntryInfoEx>(
            *buffer,
            sizeof(nt::SystemHandleInformationEx) + (i * sizeof(nt::SystemHandleTableEntryInfoEx)));
    if (!entry) {
      break;  // Unreachable: the count was checked against the buffer.
    }
    list.handles.push_back(SystemHandle{
        .pid = static_cast<std::uint32_t>(entry->unique_process_id),
        .value = entry->handle_value,
        .object = std::bit_cast<std::uintptr_t>(entry->object),
        .granted_access = entry->granted_access,
        .type_index = entry->object_type_index,
        .attributes = entry->handle_attributes,
    });
  }
  return list;
}

Result<std::vector<ObjectType>> QueryObjectTypes() {
  const nt::NtQueryObjectFn query = nt::Ntdll().query_object;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQueryObject"));
  }
  const Result<std::vector<std::byte>> buffer =
      nt::QueryGrowing(kTypesBuffer, L"NtQueryObject(ObjectTypesInformation)",
                       [query](void* data, std::size_t size) {
                         ULONG needed = 0;
                         const NTSTATUS status = query(nullptr, nt::kObjectTypesInformation, data,
                                                       static_cast<ULONG>(size), &needed);
                         return nt::QueryStatus{.status = status, .needed = needed};
                       });
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::optional<nt::ObjectTypesInformation> types =
      nt::ReadAt<nt::ObjectTypesInformation>(*buffer, 0);
  if (!types) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"NtQueryObject(ObjectTypesInformation) count"));
  }
  // Each entry is an ObjectTypeInformation, then its name padded to a pointer; the first follows
  // the count, aligned to a pointer.
  std::vector<ObjectType> result;
  result.reserve(types->number_of_types);
  std::size_t offset = sizeof(void*);
  for (ULONG i = 0; i < types->number_of_types; ++i) {
    const std::optional<nt::ObjectTypeInformation> entry =
        nt::ReadAt<nt::ObjectTypeInformation>(*buffer, offset);
    const std::optional<std::wstring> name =
        entry ? nt::StringInBuffer(*buffer, entry->type_name) : std::nullopt;
    if (!name) {
      return std::unexpected(Error::Win32(
          ERROR_INVALID_DATA, std::format(L"NtQueryObject(ObjectTypesInformation) entry {}", i)));
    }
    result.push_back(ObjectType{.index = entry->type_index, .name = *name});
    offset += sizeof(nt::ObjectTypeInformation) + AlignToPointer(entry->type_name.MaximumLength);
  }
  return result;
}

DuplicatedHandle::DuplicatedHandle(void* handle) noexcept : handle_(handle) {}

Result<DuplicatedHandle> DuplicatedHandle::Duplicate(const ProcessHandle& source,
                                                     std::uint64_t value, DuplicateAccess access) {
  HANDLE duplicate = nullptr;
  const DWORD options = access == DuplicateAccess::kSame ? DUPLICATE_SAME_ACCESS : 0;
  if (DuplicateHandle(source.get(), std::bit_cast<HANDLE>(static_cast<std::uintptr_t>(value)),
                      GetCurrentProcess(), &duplicate, DesiredAccess(access), FALSE,
                      options) == FALSE) {
    return std::unexpected(LastError(std::format(L"DuplicateHandle(0x{:X})", value)));
  }
  return DuplicatedHandle(duplicate);
}

DuplicatedHandle::DuplicatedHandle(DuplicatedHandle&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

DuplicatedHandle& DuplicatedHandle::operator=(DuplicatedHandle&& other) noexcept {
  if (this != &other) {
    if (handle_ != nullptr) {
      static_cast<void>(CloseHandle(handle_));
    }
    handle_ = std::exchange(other.handle_, nullptr);
  }
  return *this;
}

DuplicatedHandle::~DuplicatedHandle() {
  if (handle_ != nullptr) {
    static_cast<void>(CloseHandle(handle_));
  }
}

ObjectNameQuery::ObjectNameQuery()
    : buffer_(kObjectNameBuffer), query_(reinterpret_cast<void (*)()>(nt::Ntdll().query_object)) {}

void ObjectNameQuery::Run(void* handle) noexcept {
  ran_ = true;
  if (query_ == nullptr) {
    return;
  }
  ULONG needed = 0;
  status_ = reinterpret_cast<nt::NtQueryObjectFn>(query_)(
      handle, nt::kObjectNameInformation, buffer_.data(), static_cast<ULONG>(buffer_.size()),
      &needed);
}

Result<std::wstring> ObjectNameQuery::Name() const {
  if (!ran_) {
    return std::unexpected(Error::Win32(ERROR_INVALID_STATE, L"ObjectNameQuery::Name"));
  }
  if (query_ == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQueryObject"));
  }
  if (status_ < 0) {
    return std::unexpected(Error::NtStatus(status_, L"NtQueryObject(ObjectNameInformation)"));
  }
  const std::optional<UNICODE_STRING> text = nt::ReadAt<UNICODE_STRING>(buffer_, 0);
  std::optional<std::wstring> name = text ? nt::StringInBuffer(buffer_, *text) : std::nullopt;
  if (!name) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"NtQueryObject(ObjectNameInformation) name"));
  }
  return *std::move(name);
}

bool ObjectNameQuery::RefusedByDriver() const noexcept {
  return ran_ && query_ != nullptr &&
         (status_ == nt::kStatusNotSupported || status_ == nt::kStatusObjectPathInvalid ||
          status_ == nt::kStatusObjectNameInvalid || status_ == nt::kStatusInvalidDeviceRequest);
}

DeviceNameQuery::DeviceNameQuery()
    : buffer_(kDeviceNameBuffer),
      query_(reinterpret_cast<void (*)()>(nt::Ntdll().query_information_file)) {}

void DeviceNameQuery::Run(void* file) noexcept {
  ran_ = true;
  if (query_ == nullptr) {
    return;
  }
  IO_STATUS_BLOCK io_status{};
  status_ = reinterpret_cast<nt::NtQueryInformationFileFn>(query_)(
      file, &io_status, buffer_.data(), static_cast<ULONG>(buffer_.size()),
      nt::kFileVolumeNameInformation);
}

Result<std::wstring> DeviceNameQuery::Name() const {
  if (!ran_) {
    return std::unexpected(Error::Win32(ERROR_INVALID_STATE, L"DeviceNameQuery::Name"));
  }
  if (query_ == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQueryInformationFile"));
  }
  if (status_ < 0) {
    return std::unexpected(
        Error::NtStatus(status_, L"NtQueryInformationFile(FileVolumeNameInformation)"));
  }
  const std::optional<nt::FileVolumeNameInformation> info =
      nt::ReadAt<nt::FileVolumeNameInformation>(buffer_, 0);
  std::optional<std::wstring> name =
      info ? nt::ReadText(buffer_, sizeof(nt::FileVolumeNameInformation), info->device_name_length)
           : std::nullopt;
  if (!name || name->empty()) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA,
                                        L"NtQueryInformationFile(FileVolumeNameInformation) name"));
  }
  return *std::move(name);
}

Result<std::wstring> QueryObjectTypeName(void* handle) {
  const nt::NtQueryObjectFn query = nt::Ntdll().query_object;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQueryObject"));
  }
  const Result<std::vector<std::byte>> buffer =
      nt::QueryGrowing(kTypeNameBuffer, L"NtQueryObject(ObjectTypeInformation)",
                       [query, handle](void* data, std::size_t size) {
                         ULONG needed = 0;
                         const NTSTATUS status = query(handle, nt::kObjectTypeInformation, data,
                                                       static_cast<ULONG>(size), &needed);
                         return nt::QueryStatus{.status = status, .needed = needed};
                       });
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::optional<UNICODE_STRING> text = nt::ReadAt<UNICODE_STRING>(*buffer, 0);
  std::optional<std::wstring> name = text ? nt::StringInBuffer(*buffer, *text) : std::nullopt;
  if (!name) {
    return std::unexpected(
        Error::Win32(ERROR_INVALID_DATA, L"NtQueryObject(ObjectTypeInformation) name"));
  }
  return *std::move(name);
}

Result<std::wstring> QueryKeyName(void* key) {
  const nt::NtQueryKeyFn query = nt::Ntdll().query_key;
  if (query == nullptr) {
    return std::unexpected(Error::Win32(kErrorProcNotFound, L"NtQueryKey"));
  }
  const Result<std::vector<std::byte>> buffer =
      nt::QueryGrowing(kKeyNameBuffer, L"NtQueryKey(KeyNameInformation)",
                       [query, key](void* data, std::size_t size) {
                         ULONG needed = 0;
                         const NTSTATUS status = query(key, nt::kKeyNameInformation, data,
                                                       static_cast<ULONG>(size), &needed);
                         return nt::QueryStatus{.status = status, .needed = needed};
                       });
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  const std::optional<nt::KeyNameInformation> info = nt::ReadAt<nt::KeyNameInformation>(*buffer, 0);
  std::optional<std::wstring> name =
      info ? nt::ReadText(*buffer, sizeof(nt::KeyNameInformation), info->name_length)
           : std::nullopt;
  if (!name) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"NtQueryKey(KeyNameInformation)"));
  }
  return *std::move(name);
}

Result<std::uint32_t> ProcessIdOfHandle(void* process) {
  const DWORD pid = GetProcessId(process);
  if (pid == 0) {
    return std::unexpected(LastError(L"GetProcessId"));
  }
  return pid;
}

Result<ThreadIdentity> ThreadIdentityOfHandle(void* thread) {
  const DWORD pid = GetProcessIdOfThread(thread);
  if (pid == 0) {
    return std::unexpected(LastError(L"GetProcessIdOfThread"));
  }
  const DWORD tid = GetThreadId(thread);
  if (tid == 0) {
    return std::unexpected(LastError(L"GetThreadId"));
  }
  return ThreadIdentity{.pid = pid, .tid = tid};
}

Result<TokenIdentity> TokenIdentityOfHandle(void* token) {
  Result<UserSid> user = ReadTokenUser(token);
  if (!user) {
    return std::unexpected(user.error());
  }
  // A byte buffer, aligned as the structure: TOKEN_STATISTICS value-initialized holds an enum with
  // no zero value.
  alignas(TOKEN_STATISTICS) std::array<std::byte, sizeof(TOKEN_STATISTICS)> statistics{};
  DWORD size = 0;
  if (GetTokenInformation(token, TokenStatistics, statistics.data(),
                          static_cast<DWORD>(statistics.size()), &size) == FALSE) {
    return std::unexpected(LastError(L"GetTokenInformation(TokenStatistics)"));
  }
  const std::optional<LUID> logon =
      nt::ReadAt<LUID>(statistics, offsetof(TOKEN_STATISTICS, AuthenticationId));
  if (!logon) {
    return std::unexpected(Error::Win32(ERROR_INVALID_DATA, L"TokenStatistics"));
  }
  return TokenIdentity{
      .user = *std::move(user),
      .logon_id =
          (static_cast<std::uint64_t>(static_cast<std::uint32_t>(logon->HighPart)) << kHighShift) |
          logon->LowPart};
}

}  // namespace qi::native
