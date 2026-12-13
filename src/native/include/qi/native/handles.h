#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/native/values.h"

namespace qi::native {

// One entry of NtQuerySystemInformation(SystemExtendedHandleInformation).
struct SystemHandle {
  std::uint32_t pid = 0;
  std::uint64_t value = 0;   // The handle value in its process.
  std::uint64_t object = 0;  // The object's kernel address; 0 where the system withholds it.
  std::uint32_t granted_access = 0;
  std::uint16_t type_index = 0;  // An ObjectType::index.
  std::uint32_t attributes =
      0;  // OBJ_PROTECT_CLOSE (1), OBJ_INHERIT (2), OBJ_AUDIT_OBJECT_CLOSE (4).
};

struct SystemHandleList {
  std::vector<SystemHandle> handles;  // In the order the system returned them.
  std::size_t buffer_bytes = 0;       // The buffer the successful call filled.
};

// The first buffer QuerySystemHandles allocates.
inline constexpr std::size_t kDefaultHandleBuffer = std::size_t{1} << 20U;

// Every handle of every process, from one call whose buffer starts at `initial_buffer` bytes and
// grows on STATUS_INFO_LENGTH_MISMATCH.
[[nodiscard]] Result<SystemHandleList> QuerySystemHandles(
    std::size_t initial_buffer = kDefaultHandleBuffer);

// One object type (NtQueryObject(ObjectTypesInformation)): SystemHandle::type_index names it.
struct ObjectType {
  std::uint16_t index = 0;
  std::wstring name;  // "File", "Key", "Process", ...
};

[[nodiscard]] Result<std::vector<ObjectType>> QueryObjectTypes();

// The access a duplicate asks for.
enum class DuplicateAccess : std::uint8_t {
  kNone,          // 0: enough for NtQueryObject(ObjectNameInformation).
  kSame,          // The source handle's own access (DUPLICATE_SAME_ACCESS), for NtQueryKey.
  kQueryProcess,  // PROCESS_QUERY_LIMITED_INFORMATION
  kQueryThread,   // THREAD_QUERY_LIMITED_INFORMATION
  kQueryToken,    // TOKEN_QUERY
};

// Another process's handle duplicated into this process (DuplicateHandle), closed on destruction.
class DuplicatedHandle {
 public:
  // `source` holds PROCESS_DUP_HANDLE (ProcessAccess::kDuplicateHandles, or Current). Fails with
  // DuplicateHandle's error: ERROR_INVALID_HANDLE for a value closed since it was read,
  // ERROR_NOT_SUPPORTED for a type that cannot be duplicated (EtwRegistration),
  // ERROR_ACCESS_DENIED when this token may not have `access`.
  [[nodiscard]] static Result<DuplicatedHandle> Duplicate(const ProcessHandle& source,
                                                          std::uint64_t value,
                                                          DuplicateAccess access);

  DuplicatedHandle(DuplicatedHandle&& other) noexcept;
  DuplicatedHandle& operator=(DuplicatedHandle&& other) noexcept;
  DuplicatedHandle(const DuplicatedHandle&) = delete;
  DuplicatedHandle& operator=(const DuplicatedHandle&) = delete;
  ~DuplicatedHandle();

  // The HANDLE, owned by this object; null after a move.
  [[nodiscard]] void* get() const noexcept { return handle_; }

 private:
  explicit DuplicatedHandle(void* handle) noexcept;

  void* handle_;
};

// NtQueryObject(ObjectNameInformation) into a buffer allocated at construction and sized for the
// longest name, so Run allocates nothing and takes no lock: the blocking region of
// workers::InCall::Run. One query at a time.
class ObjectNameQuery {
 public:
  ObjectNameQuery();

  // One call on `handle`. Blocks without end on a file object with pending synchronous I/O.
  void Run(void* handle) noexcept;
  // What the last Run read: the name, empty for an unnamed object. Fails with its NTSTATUS,
  // ERROR_PROC_NOT_FOUND when ntdll lacks the export, or ERROR_INVALID_STATE before any Run.
  [[nodiscard]] Result<std::wstring> Name() const;
  // Whether the last Run failed with a status a file object's driver returns when it cannot name
  // the file (STATUS_NOT_SUPPORTED, STATUS_OBJECT_PATH_INVALID, STATUS_OBJECT_NAME_INVALID,
  // STATUS_INVALID_DEVICE_REQUEST): a DeviceNameQuery can then name the device.
  [[nodiscard]] bool RefusedByDriver() const noexcept;

 private:
  std::vector<std::byte> buffer_;
  void (*query_)() = nullptr;  // NtQueryObject; null when ntdll lacks it.
  std::int32_t status_ = 0;
  bool ran_ = false;
};

// NtQueryInformationFile(FileVolumeNameInformation): the device a file object is open on,
// \Device\NamedPipe or \Device\HarddiskVolume3, with no file path. Same buffer and one-query rules
// as ObjectNameQuery.
class DeviceNameQuery {
 public:
  DeviceNameQuery();

  // One call on `file`; may block like ObjectNameQuery::Run. A handle to another object type fails
  // with STATUS_OBJECT_TYPE_MISMATCH.
  void Run(void* file) noexcept;
  // The device name the last Run read. Fails with its NTSTATUS, ERROR_PROC_NOT_FOUND when ntdll
  // lacks the export, or ERROR_INVALID_STATE before any Run.
  [[nodiscard]] Result<std::wstring> Name() const;

 private:
  std::vector<std::byte> buffer_;
  void (*query_)() = nullptr;  // NtQueryInformationFile; null when ntdll lacks it.
  std::int32_t status_ = 0;
  bool ran_ = false;
};

// The type name of the object `handle` refers to (NtQueryObject(ObjectTypeInformation), declared
// in winternl.h). Takes no file-object lock, so it does not block on pending I/O.
[[nodiscard]] Result<std::wstring> QueryObjectTypeName(void* handle);

// The key's full NT name (NtQueryKey(KeyNameInformation)), \REGISTRY\MACHINE\...
[[nodiscard]] Result<std::wstring> QueryKeyName(void* key);

// GetProcessId on a process handle with PROCESS_QUERY_LIMITED_INFORMATION.
[[nodiscard]] Result<std::uint32_t> ProcessIdOfHandle(void* process);

struct ThreadIdentity {
  std::uint32_t pid = 0;
  std::uint32_t tid = 0;
};

// GetProcessIdOfThread and GetThreadId on a thread handle with THREAD_QUERY_LIMITED_INFORMATION.
[[nodiscard]] Result<ThreadIdentity> ThreadIdentityOfHandle(void* thread);

struct TokenIdentity {
  UserSid user;
  std::uint64_t logon_id = 0;  // TokenStatistics' AuthenticationId, high part first.
};

// TokenUser and TokenStatistics of a token handle with TOKEN_QUERY.
[[nodiscard]] Result<TokenIdentity> TokenIdentityOfHandle(void* token);

}  // namespace qi::native
