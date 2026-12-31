# Undocumented interfaces

The probes, layout tables and decoders of [`native`](../README.md), and its reads of other
processes.

The first use of any undocumented interface resolves all of them from `ntdll` with `GetProcAddress`
(`src/nt/ntdll.cpp`); an export the running build lacks stays null. The declarations in
`src/nt/ntdll.h` are written from the System Informer NT headers (phnt, MIT, license in
`src/nt/LICENSE-phnt.txt`), only those in use. A query whose result varies in size runs through
`nt::QueryGrowing`, which grows a `std::vector<std::byte>` on `STATUS_INFO_LENGTH_MISMATCH`,
`STATUS_BUFFER_OVERFLOW` or `STATUS_BUFFER_TOO_SMALL` up to 64 MiB (256 MiB for the system handle
table). Results are copied out with
`nt::ReadAt` and `nt::StringInBuffer`, which check bounds and need no alignment.

## Probes

`RunProbes` calls one probe per registered interface (`src/probes/probes.cpp`) and reports each
as available or "unavailable on this Windows build" with the reason. A feature chooses its
implementation from the report and does not call an interface the report lists as unavailable.
`QueryProcessFlags` and `QueryMappedFileName` are called without consulting the report, each
checking its own reply.
`RunProbes` blocks while it walks the system handle table and loads `psapi.dll`: call it from a
worker.

A probe resolves the export, calls it on this process, a probe event, `HKLM\SOFTWARE` or the Windows
directory, and checks the decoded answer as the table says: against a documented API where one
exists, otherwise against a known value or bounds (a counter never goes down between two reads, for
example). The process entry and `CommitLimit` comparisons are retried once, since their values can
change between the reads.

The probe of the `SystemProcessInformation` layout compares this process's entry with documented
calls made before and after the query. Its upper bound on `WorkingSetPrivateSize` needs
`PROCESS_MEMORY_COUNTERS_EX2::PrivateWorkingSetSize`: 19045 accepts the structure and leaves the
field 0, and a 0 read skips the bound, which only weakens the check.

A 64-bit layout probe reads this process through its row and compares every field a reader uses
(`src/layouts/layout_check.h`). A WOW64 layout probe only finds the row; the WOW64 check runs at the
first WOW64 read ([Layout tables](#layout-tables)).

| Interface | Checked against |
|---|---|
| `RtlGetVersion` | Build number not 0 |
| `NtQuerySystemInformation(SystemExtendedHandleInformation)` | The probe event's handle, its access and a nonzero type index |
| `NtQueryObject(ObjectTypesInformation)` | The documented `ObjectTypeInformation` name of the probe event |
| `NtQueryObject(ObjectNameInformation)`, `NtQueryKey(KeyNameInformation)` | The name of `HKLM\SOFTWARE` |
| `NtQueryInformationFile(FileVolumeNameInformation)` | The Windows directory's device: `QueryDosDeviceW` of its drive |
| `NtQueryInformationProcess(ProcessCommandLineInformation)` | `GetCommandLineW` |
| `NtQueryInformationProcess(ProcessBasicInformation, extended)` | The full structure returned, `UniqueProcessId` equal to `GetCurrentProcessId`, `IsSecureProcess` clear |
| `NtQueryVirtualMemory(MemoryMappedFilenameInformation)` | This executable's file name |
| `NtQueryVirtualMemory(MemoryImageInformation)` | `ImageNotExecutable` clear on this executable, set on `System32\cmd.exe` mapped with `LOAD_LIBRARY_AS_IMAGE_RESOURCE` |
| `NtQueryInformationThread(ThreadQuerySetWin32StartAddress)` | The calling thread's start address lies in a module of this process |
| PEB loader and `RTL_USER_PROCESS_PARAMETERS` layouts, 64-bit and WOW64 | [Layout tables](#layout-tables) |
| `SystemProcessInformation` layout | Documented calls on this process |
| `SystemProcessorPerformanceInformation` and `SystemInterruptInformation` layout | Bounds, and one entry per processor of the thread's group |
| `SystemPerformanceInformation` layout | Bounds, and `CommitLimit` from `GetPerformanceInfo` |

A new undocumented interface gets an entry in `kProbes` (`src/probes/probes.cpp`) and a row here.

## Layout tables

A structure whose layout can differ by build has a table in `src/layouts/<structure>.cpp`: rows
of a build range, a process width (64-bit or WOW64), the offsets, and the builds the offsets
were verified on, per host architecture. `layouts::FindRow` returns the row for a build or
null; with no row, the features reading that structure are unavailable on the build. The newest
row of each width ends at `kOpenEnded` and covers every later build; the rows below it keep
closed ranges. ARM64 rows are unverified until the hosted ARM64 runner runs the native-access
tests.

| Table | Structures | Builds | Verified |
|---|---|---|---|
| `peb_loader.cpp` | PEB, `PEB_LDR_DATA`, `LDR_DATA_TABLE_ENTRY`, `LDR_DDAG_NODE` | 19041 and later | x64: 19045, 20348, 26100, 26300 |
| `process_parameters.cpp` | `PEB.ProcessParameters`, `RTL_USER_PROCESS_PARAMETERS` | 19041 and later | x64: 19045, 20348, 26100, 26300 |
| `system_information.cpp` | The fields `winternl.h` leaves reserved in `SYSTEM_PROCESS_INFORMATION`, `SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION`, `SYSTEM_INTERRUPT_INFORMATION` and `SYSTEM_PERFORMANCE_INFORMATION`; 64-bit only (QInternals reads its own system). Entry sizes are `winternl.h`'s, not row fields | 19041 and later | None |

A row is checked against a live process on every build missing from its verified list. A WOW64
reader takes its rows from `CheckedWow64Rows`, not `FindRow`.

| Width | Check | When | On a mismatch |
|---|---|---|---|
| 64-bit | `CheckPebLoaderRow`, `CheckLoadCountInThisProcess` and `CheckProcessParametersRow` on this process | Every startup, by the probe, verified build or not; a failed loader check runs once more, since the walk takes no loader lock | The probe reports the layout unavailable |
| WOW64 | `CheckPebLoaderRow` and `CheckProcessParametersRow` on a 32-bit `SysWOW64\cmd.exe` started for it (`RunWow64LayoutCheck`) | The first `CheckedWow64Rows` call on a build missing from either row's verified list; the result is kept for the process. The call blocks for up to 15 s; its stop token ends it, and the next call checks again | `CheckedWow64Rows` fails, so every WOW64 read is unavailable; without `SysWOW64` it fails with `ERROR_NOT_SUPPORTED` |

Each field a reader uses is compared with a documented value where one exists; the rest have
bounds only:

| Field | Compared with |
|---|---|
| `DllBase`, `FullDllName`, `BaseDllName`, `SizeOfImage` | `K32EnumProcessModulesEx`, `K32GetModuleFileNameExW`, `K32GetModuleInformation`; the first entry is the executable at `PEB.ImageBaseAddress` |
| `LoadTime` | Between `GetProcessTimes` creation and now, with 1 s of slack on each side |
| `Flags` | Bounds: `InLegacyLists`, `InIndexes` and `InExceptionTable` set, `MarkedForRemoval`, `LoadInProgress` and `ProcessAttachFailed` clear (`PlausibleLoaderFlags`) |
| `LoadReason` | Bounds: -1 or 0 to 9 |
| `DdagNode` | The node's `Modules` list holds the entry's `NodeModuleLink` |
| `LDR_DDAG_NODE.LoadCount` | 64-bit: rises by one when `psapi.dll` is loaded a second time. WOW64: bounds only, nonzero |
| `CommandLine`, `ImagePathName`, `CurrentDirectory` | `GetCommandLineW` and the other documented calls, or the values the child was started with |
| `Environment` | Holds the `SystemRoot` value this process reports |
| `EnvironmentSize` | Bounds: at least the block's length, at most 16 MiB, within its memory region (`VirtualQueryEx`) |

`ObsoleteLoadCount` is in the loader row but read by no reader, so no check covers it. The
child prints one line before the check reads it, so its static imports are loaded; it inherits
only its two pipe ends (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`). The `Wow64Child` owner terminates
the child and closes its handles on every path.

## System information decoders

The `system_information.cpp` rows are checked by their probes at every startup
([Probes](#probes)). Every row field ends inside its entry (`static_assert`). The decoders
bounds-check every entry, and a reply that breaks one of these rules fails the query with
`ERROR_INVALID_DATA`:

- A `SystemProcessInformation` entry, its name and each `NextEntryOffset` stay inside the reply. An
  offset must be a multiple of 8 and pass the entry.
- A process ID must fit 32 bits; the reason names `UniqueProcessId` or
  `InheritedFromUniqueProcessId`.
- The two processor replies must hold the same number of whole entries, so a grown entry is refused.

The thread records after a process entry refuse nothing: records that do not fit the entry, or whose
process ID is not the entry's, leave that process's `suspended` unknown. `winternl.h` declares the
record (`SYSTEM_THREAD_INFORMATION`) but not the meaning of its state and wait reason.

`SystemProcessorPerformanceInformation` returns the calling thread's processor group only: on a
system with more than 64 logical processors the per-processor counters cover one group (assumed for
`SystemInterruptInformation` too; not measured, since no test host has more than one group).

## Reading another process

The loader readers read through `RemoteMemory` (`src/remote_memory.h`): `ProcessRemoteMemory`
calls `ReadProcessMemory` through the `SystemCalls` (`system_calls.h`) its caller gives, which can
end a read that does not return ([workers
README](../../workers/README.md#reads-of-other-processes)); `BufferRemoteMemory` serves a byte
buffer to the tests and the `loader_walk` fuzz target. `layouts::ReadLoaderList` walks
`InLoadOrderModuleList` from a PEB and reports where the walk ended (`LoaderWalkEnd`), never a hang:

| End | When |
|---|---|
| `kComplete` | Back at the head, whose Blink names the last entry |
| `kTooLong` | The link cap reached (`kMaxLoaderEntries`, 16,384, for `ReadLoaderLists`), or 8 MiB of names: 500 modules with paths of 200 characters have 0.2 MiB |
| `kCycle` | A link to an entry already decoded |
| `kChanged` | A link of 0, an entry or name that cannot be read, or a Blink that does not name the entry before it: the walk takes no loader lock |

`ReadLoaderLists` reads the native list and, for a WOW64 process, the PEB32 list
(`CheckedWow64Rows`), each once more when it ended `kChanged`, and `PEB.ImageBaseAddress`
(`LoaderLists::image_base`). `ReadMappedRegions` walks
`VirtualQueryEx` on a `PROCESS_QUERY_LIMITED_INFORMATION` handle, one entry per image or mapped
allocation, named by `GetMappedFileNameW`, up to 262,144 allocations and 64 MiB of names a process
(`RegionLimits`; a browser has some 5,000 with 1 MiB); past either the list is marked `cut`.
`ReadKernelDrivers` fails with
`ERROR_PRIVILEGE_NOT_HELD` when every base is 0 (withheld from a token without administrator
rights; measured on 26300), and names only drivers with a nonzero base: the lookup by base would
give a 0 base whichever driver it meets first.

`layouts::ReadFirstLoaderEntries` and `layouts::ReadProcessParameters` decode a live process
through a row for the layout checks; the first follows at most the number of loader links it is
given and fails on `kCycle` or `kChanged`. Until the
target's loader normalizes the parameters block, `Flags` lacks `RTL_USER_PROC_PARAMS_NORMALIZED`
and each string's `Buffer` is an offset from the block; `ReadProcessParametersAt` adds the
block address in that case. Memory read from another process is untrusted: `ReadProcessBytes`
fails unless every byte is read, and every field is bounds-checked against the bytes read.
