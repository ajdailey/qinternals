// Probes of the ntdll information classes: each calls the class on this process, on a probe
// event, on HKLM\SOFTWARE or on the Windows directory and checks the decoded answer against a
// documented API.

#include <wil/resource.h>
#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nt/ntdll.h"
#include "nt/query_buffer.h"
#include "probes/probe_list.h"
#include "process_info.h"
#include "qi/native/devices.h"
#include "qi/native/handles.h"
#include "qi/native/text.h"
#include "qi/native/threads.h"
#include "qi/native/windows_build.h"

namespace qi::native::probes {
namespace {

// The name NtQueryObject and NtQueryKey give HKLM\SOFTWARE.
constexpr std::wstring_view kSoftwareKeyName = L"\\REGISTRY\\MACHINE\\SOFTWARE";
// First buffer sizes; QueryGrowing grows them.
constexpr std::size_t kNameBuffer = 1024;
constexpr std::size_t kTypesBuffer = std::size_t{64} << 10U;
constexpr std::size_t kHandleTableBuffer = std::size_t{1} << 20U;
// The access the probe event is created with; its handle entry grants exactly this.
constexpr DWORD kProbeEventAccess = SYNCHRONIZE | EVENT_MODIFY_STATE;
// OBJECT_TYPE_INFORMATION.TypeIndex is a UCHAR.
constexpr std::size_t kTypeIndexes = 256;

[[nodiscard]] Outcome Unavailable(std::wstring reason) {
  return std::unexpected(std::move(reason));
}

[[nodiscard]] Outcome MissingExport(std::wstring_view name) {
  return Unavailable(std::format(L"ntdll does not export {}", name));
}

[[nodiscard]] Outcome Mismatch(std::wstring_view what, std::wstring_view actual,
                               std::wstring_view expected) {
  return Unavailable(std::format(L"{} is '{}', expected '{}'", what, actual, expected));
}

// HKLM\SOFTWARE opened for KEY_QUERY_VALUE.
[[nodiscard]] Result<wil::unique_hkey> OpenSoftwareKey() {
  wil::unique_hkey key;
  const LSTATUS status =
      RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_QUERY_VALUE, key.put());
  if (status != ERROR_SUCCESS) {
    return std::unexpected(
        Error::Win32(static_cast<std::uint32_t>(status), L"RegOpenKeyExW(HKLM\\SOFTWARE)"));
  }
  return key;
}

// An unnamed event opened with kProbeEventAccess.
[[nodiscard]] Result<wil::unique_handle> CreateProbeEvent() {
  wil::unique_handle event(CreateEventExW(nullptr, nullptr, 0, kProbeEventAccess));
  if (!event) {
    const DWORD error = GetLastError();
    return std::unexpected(Error::Win32(error, L"CreateEventExW"));
  }
  return event;
}

[[nodiscard]] constexpr std::size_t AlignToPointer(std::size_t size) noexcept {
  return (size + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
}

// The UNICODE_STRING at the start of a query's buffer, with its text inside the buffer.
[[nodiscard]] std::optional<std::wstring> LeadingString(std::span<const std::byte> buffer) {
  const std::optional<UNICODE_STRING> text = nt::ReadAt<UNICODE_STRING>(buffer, 0);
  return text ? nt::StringInBuffer(buffer, *text) : std::nullopt;
}

}  // namespace

Outcome ProbeRtlGetVersion(const Context& /*context*/) {
  const Result<WindowsBuild> build = QueryWindowsBuild();
  if (!build) {
    return Unavailable(build.error().ToString());
  }
  if (build->build == 0) {
    return Unavailable(L"RtlGetVersion reports build 0");
  }
  return {};
}

Outcome ProbeExtendedHandleInformation(const Context& /*context*/) {
  const nt::NtQuerySystemInformationFn query = nt::Ntdll().query_system_information;
  if (query == nullptr) {
    return MissingExport(L"NtQuerySystemInformation");
  }
  const Result<wil::unique_handle> event = CreateProbeEvent();
  if (!event) {
    return Unavailable(event.error().ToString());
  }
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      kHandleTableBuffer, L"NtQuerySystemInformation(SystemExtendedHandleInformation)",
      [query](void* data, std::size_t size) {
        ULONG needed = 0;
        const NTSTATUS status =
            query(nt::kSystemExtendedHandleInformation, data, static_cast<ULONG>(size), &needed);
        return nt::QueryStatus{.status = status, .needed = needed};
      });
  if (!buffer) {
    return Unavailable(buffer.error().ToString());
  }
  const std::optional<nt::SystemHandleInformationEx> header =
      nt::ReadAt<nt::SystemHandleInformationEx>(*buffer, 0);
  if (!header) {
    return Unavailable(L"no handle table header");
  }
  const std::uintptr_t process_id = GetCurrentProcessId();
  const auto handle_value = std::bit_cast<std::uintptr_t>(event->get());
  for (std::size_t i = 0; i < header->number_of_handles; ++i) {
    const std::optional<nt::SystemHandleTableEntryInfoEx> entry =
        nt::ReadAt<nt::SystemHandleTableEntryInfoEx>(
            *buffer,
            sizeof(nt::SystemHandleInformationEx) + (i * sizeof(nt::SystemHandleTableEntryInfoEx)));
    if (!entry) {
      return Unavailable(std::format(L"handle entry {} of {} outside the {}-byte table", i,
                                     header->number_of_handles, buffer->size()));
    }
    if (entry->unique_process_id == process_id && entry->handle_value == handle_value) {
      if (entry->granted_access != kProbeEventAccess || entry->object_type_index == 0) {
        return Unavailable(std::format(
            L"the probe event's entry has access 0x{:X}, type index {}; expected access 0x{:X}",
            entry->granted_access, entry->object_type_index, kProbeEventAccess));
      }
      return {};
    }
  }
  return Unavailable(std::format(L"no entry for this process's handle 0x{:X} among {}",
                                 handle_value, header->number_of_handles));
}

Outcome ProbeObjectTypesInformation(const Context& /*context*/) {
  const nt::NtQueryObjectFn query = nt::Ntdll().query_object;
  if (query == nullptr) {
    return MissingExport(L"NtQueryObject");
  }
  const Result<wil::unique_handle> event = CreateProbeEvent();
  if (!event) {
    return Unavailable(event.error().ToString());
  }
  // ObjectTypeInformation for one handle is documented (PUBLIC_OBJECT_TYPE_INFORMATION).
  const Result<std::vector<std::byte>> type =
      nt::QueryGrowing(kNameBuffer, L"NtQueryObject(ObjectTypeInformation)",
                       [query, &event](void* data, std::size_t size) {
                         ULONG needed = 0;
                         const NTSTATUS status = query(event->get(), nt::kObjectTypeInformation,
                                                       data, static_cast<ULONG>(size), &needed);
                         return nt::QueryStatus{.status = status, .needed = needed};
                       });
  if (!type) {
    return Unavailable(type.error().ToString());
  }
  const std::optional<std::wstring> event_type = LeadingString(*type);
  if (!event_type || event_type->empty()) {
    return Unavailable(L"no type name for the probe event");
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
    return Unavailable(buffer.error().ToString());
  }
  const std::optional<nt::ObjectTypesInformation> types =
      nt::ReadAt<nt::ObjectTypesInformation>(*buffer, 0);
  if (!types || types->number_of_types == 0) {
    return Unavailable(L"no type entry");
  }
  // Each entry is an ObjectTypeInformation, then its name padded to a pointer; the first follows
  // the count, aligned to a pointer.
  std::array<bool, kTypeIndexes> seen{};
  bool found = false;
  std::size_t offset = sizeof(void*);
  for (ULONG i = 0; i < types->number_of_types; ++i) {
    const std::optional<nt::ObjectTypeInformation> entry =
        nt::ReadAt<nt::ObjectTypeInformation>(*buffer, offset);
    const std::optional<std::wstring> name =
        entry ? nt::StringInBuffer(*buffer, entry->type_name) : std::nullopt;
    if (!name || name->empty() || entry->type_index == 0 || seen.at(entry->type_index)) {
      return Unavailable(
          std::format(L"type entry {} of {} not decoded", i, types->number_of_types));
    }
    seen.at(entry->type_index) = true;
    found = found || *name == *event_type;
    offset += sizeof(nt::ObjectTypeInformation) + AlignToPointer(entry->type_name.MaximumLength);
  }
  if (!found) {
    return Unavailable(std::format(L"no type entry named '{}'", *event_type));
  }
  return {};
}

Outcome ProbeObjectNameInformation(const Context& /*context*/) {
  const nt::NtQueryObjectFn query = nt::Ntdll().query_object;
  if (query == nullptr) {
    return MissingExport(L"NtQueryObject");
  }
  const Result<wil::unique_hkey> key = OpenSoftwareKey();
  if (!key) {
    return Unavailable(key.error().ToString());
  }
  const Result<std::vector<std::byte>> buffer =
      nt::QueryGrowing(kNameBuffer, L"NtQueryObject(ObjectNameInformation)",
                       [query, &key](void* data, std::size_t size) {
                         ULONG needed = 0;
                         const NTSTATUS status = query(key->get(), nt::kObjectNameInformation, data,
                                                       static_cast<ULONG>(size), &needed);
                         return nt::QueryStatus{.status = status, .needed = needed};
                       });
  if (!buffer) {
    return Unavailable(buffer.error().ToString());
  }
  const std::optional<std::wstring> name = LeadingString(*buffer);
  if (!name || !EqualsIgnoringCase(*name, kSoftwareKeyName)) {
    return Mismatch(L"the object name of HKLM\\SOFTWARE", name.value_or(L""), kSoftwareKeyName);
  }
  return {};
}

Outcome ProbeKeyNameInformation(const Context& /*context*/) {
  const nt::NtQueryKeyFn query = nt::Ntdll().query_key;
  if (query == nullptr) {
    return MissingExport(L"NtQueryKey");
  }
  const Result<wil::unique_hkey> key = OpenSoftwareKey();
  if (!key) {
    return Unavailable(key.error().ToString());
  }
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      kNameBuffer, L"NtQueryKey(KeyNameInformation)", [query, &key](void* data, std::size_t size) {
        ULONG needed = 0;
        const NTSTATUS status =
            query(key->get(), nt::kKeyNameInformation, data, static_cast<ULONG>(size), &needed);
        return nt::QueryStatus{.status = status, .needed = needed};
      });
  if (!buffer) {
    return Unavailable(buffer.error().ToString());
  }
  const std::optional<nt::KeyNameInformation> info = nt::ReadAt<nt::KeyNameInformation>(*buffer, 0);
  const std::optional<std::wstring> name =
      info ? nt::ReadText(*buffer, sizeof(nt::KeyNameInformation), info->name_length)
           : std::nullopt;
  if (!name || !EqualsIgnoringCase(*name, kSoftwareKeyName)) {
    return Mismatch(L"the key name of HKLM\\SOFTWARE", name.value_or(L""), kSoftwareKeyName);
  }
  return {};
}

Outcome ProbeProcessCommandLine(const Context& /*context*/) {
  const nt::NtQueryInformationProcessFn query = nt::Ntdll().query_information_process;
  if (query == nullptr) {
    return MissingExport(L"NtQueryInformationProcess");
  }
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      kNameBuffer, L"NtQueryInformationProcess(ProcessCommandLineInformation)",
      [query](void* data, std::size_t size) {
        ULONG needed = 0;
        const NTSTATUS status = query(GetCurrentProcess(), nt::kProcessCommandLineInformation, data,
                                      static_cast<ULONG>(size), &needed);
        return nt::QueryStatus{.status = status, .needed = needed};
      });
  if (!buffer) {
    return Unavailable(buffer.error().ToString());
  }
  const std::wstring_view expected = GetCommandLineW();
  const std::optional<std::wstring> command_line = LeadingString(*buffer);
  if (!command_line || *command_line != expected) {
    return Mismatch(L"this process's command line", command_line.value_or(L""), expected);
  }
  return {};
}

Outcome ProbeSecureProcessFlag(const Context& /*context*/) {
  const nt::NtQueryInformationProcessFn query = nt::Ntdll().query_information_process;
  if (query == nullptr) {
    return MissingExport(L"NtQueryInformationProcess");
  }
  nt::ProcessExtendedBasicInformation info{};
  info.size = sizeof(info);
  ULONG returned = 0;
  const NTSTATUS status =
      query(GetCurrentProcess(), nt::kProcessBasicInformation, &info, sizeof(info), &returned);
  if (status < 0) {
    return Unavailable(
        Error::NtStatus(status, L"NtQueryInformationProcess(ProcessBasicInformation, extended)")
            .ToString());
  }
  if (returned != sizeof(info)) {
    return Unavailable(std::format(L"{} bytes returned, expected {}", returned, sizeof(info)));
  }
  if (info.basic_info.UniqueProcessId != GetCurrentProcessId()) {
    return Mismatch(L"the process ID", std::to_wstring(info.basic_info.UniqueProcessId),
                    std::to_wstring(GetCurrentProcessId()));
  }
  if ((info.flags & nt::kIsSecureProcess) != 0) {
    return Unavailable(L"this process is marked secure");
  }
  return {};
}

Outcome ProbeMappedFileName(const Context& /*context*/) {
  const nt::NtQueryVirtualMemoryFn query = nt::Ntdll().query_virtual_memory;
  if (query == nullptr) {
    return MissingExport(L"NtQueryVirtualMemory");
  }
  const Result<std::wstring> path = ModuleFileName(nullptr);
  if (!path) {
    return Unavailable(path.error().ToString());
  }
  void* const image = GetModuleHandleW(nullptr);
  const Result<std::vector<std::byte>> buffer = nt::QueryGrowing(
      kNameBuffer, L"NtQueryVirtualMemory(MemoryMappedFilenameInformation)",
      [query, image](void* data, std::size_t size) {
        SIZE_T needed = 0;
        const NTSTATUS status = query(GetCurrentProcess(), image,
                                      nt::kMemoryMappedFilenameInformation, data, size, &needed);
        return nt::QueryStatus{.status = status, .needed = needed};
      });
  if (!buffer) {
    return Unavailable(buffer.error().ToString());
  }
  const std::optional<std::wstring> name = LeadingString(*buffer);
  const std::wstring_view expected = FileNamePart(*path);
  if (!name || !EqualsIgnoringCase(FileNamePart(*name), expected)) {
    return Mismatch(L"the file mapped at this executable's base", name.value_or(L""), expected);
  }
  return {};
}

Outcome ProbeImageInformation(const Context& /*context*/) {
  const nt::NtQueryVirtualMemoryFn query = nt::Ntdll().query_virtual_memory;
  if (query == nullptr) {
    return MissingExport(L"NtQueryVirtualMemory");
  }
  const auto not_executable = [query](void* base) -> Result<bool> {
    nt::MemoryImageInformation information{};
    const NTSTATUS status = query(GetCurrentProcess(), base, nt::kMemoryImageInformation,
                                  &information, sizeof(information), nullptr);
    if (status < 0) {
      return std::unexpected(
          Error::NtStatus(status, L"NtQueryVirtualMemory(MemoryImageInformation)"));
    }
    return (information.image_flags & nt::kImageNotExecutable) != 0;
  };
  const Result<bool> executable = not_executable(GetModuleHandleW(nullptr));
  if (!executable || *executable) {
    return Unavailable(executable ? std::wstring(L"this executable is marked not executable")
                                  : executable.error().ToString());
  }
  const Result<std::wstring> windows = WindowsDirectory();
  if (!windows) {
    return Unavailable(windows.error().ToString());
  }
  // cmd.exe, which this process has not loaded, mapped as a resource: this executable mapped so
  // read executable on 20348 and 26100 (the loaded module returned, assumed). The handle's low
  // bits mark the mapping kind.
  const std::wstring command = *windows + L"\\System32\\cmd.exe";
  const wil::unique_hmodule resource(
      LoadLibraryExW(command.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE));
  if (!resource) {
    const DWORD error = GetLastError();
    return Unavailable(
        Error::Win32(error, L"LoadLibraryExW(LOAD_LIBRARY_AS_IMAGE_RESOURCE)").ToString());
  }
  constexpr std::uintptr_t kHandleFlags = 0x3;
  const Result<bool> mapped = not_executable(
      std::bit_cast<void*>(std::bit_cast<std::uintptr_t>(resource.get()) & ~kHandleFlags));
  if (!mapped || !*mapped) {
    return Unavailable(mapped ? std::wstring(L"an image-resource mapping is not marked")
                              : mapped.error().ToString());
  }
  return {};
}

Outcome ProbeVolumeNameInformation(const Context& /*context*/) {
  if (nt::Ntdll().query_information_file == nullptr) {
    return MissingExport(L"NtQueryInformationFile");
  }
  const Result<std::wstring> windows = WindowsDirectory();
  if (!windows || windows->empty()) {
    return Unavailable(windows ? std::wstring(L"GetWindowsDirectoryW is empty")
                               : windows.error().ToString());
  }
  const std::wstring_view letter(windows->data(), 1);
  const std::vector<DriveDevice> drives = QueryDriveDevices();
  const auto drive = std::ranges::find_if(drives, [letter](const DriveDevice& entry) {
    return EqualsIgnoringCase(std::wstring_view(&entry.letter, 1), letter);
  });
  if (drive == drives.end()) {
    return Unavailable(std::format(L"QueryDosDeviceW gives no device for '{}'", *windows));
  }
  const wil::unique_hfile directory(
      CreateFileW(windows->c_str(), FILE_READ_ATTRIBUTES,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!directory) {
    const DWORD error = GetLastError();
    return Unavailable(Error::Win32(error, L"CreateFileW(Windows directory)").ToString());
  }
  DeviceNameQuery query;
  query.Run(directory.get());
  const Result<std::wstring> name = query.Name();
  if (!name) {
    return Unavailable(name.error().ToString());
  }
  if (!EqualsIgnoringCase(*name, drive->target)) {
    return Mismatch(L"the device of the Windows directory", *name, drive->target);
  }
  return {};
}

Outcome ProbeThreadStartAddress(const Context& /*context*/) {
  if (nt::Ntdll().query_information_thread == nullptr) {
    return MissingExport(L"NtQueryInformationThread");
  }
  if (ThreadStartModule(CurrentThreadId()).empty()) {
    return Unavailable(L"the calling thread's start address is in no module of this process");
  }
  return {};
}

}  // namespace qi::native::probes
