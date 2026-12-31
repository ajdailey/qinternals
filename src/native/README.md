# native

The native-access library: owner types for Windows resources, scoped token state, elevation,
the Windows build, the string table reader, thread and console control calls, stack capture,
and the probes and layout tables for the undocumented Windows interfaces QInternals uses. It is
the only library that includes NT headers, resolves exports at run time or uses
`reinterpret_cast`; Semgrep rules `nt-headers-in-native`,
`nt-calls-in-native`, `dynamic-loading-in-native` and `reinterpret-cast-in-native` fail those
anywhere else, except that the last two also allow the undocumented UI interfaces in
[`src/ui_native`](../ui_native/README.md). `process-opens-in-native` and `network-in-native` fail a
process or thread open, a handle copy and network code outside `src/native/src`, tests exempt.

## Public interface

Headers under `include/qi/native/` use QInternals and standard C++ types only (Semgrep rule
`public-headers-qinternals-types`). A failure the caller handles is a `qi::Result<T>` carrying the
Win32 error or NTSTATUS and the call that returned it. Three calls report less: `WriteStandard`
returns false, `QueryDriveDevices` leaves out a letter whose query fails, and `LocalTimeNow` returns
zeros.

| Header | Purpose and caller requirement |
|---|---|
| `elevation.h`, `windows_build.h`, `system_info.h` | Elevation, build, edition, architecture, app mode, local time, environment and executable path. `FolderOf` keeps a volume root's separator |
| `scoped_privilege.h`, `scoped_impersonation.h` | Token state ([below](#scoped-token-state)) |
| `etw_owners.h` | ETW session and trace owners ([below](#owner-types)) |
| `etw_calls.h` | ETW controller and consumer calls, and an event's TDH schema ([docs/etw.md](docs/etw.md#etw-calls)) |
| `etw_filter_events.h` | The minifilter callback events of a system-logger session ([docs/etw.md](docs/etw.md)) |
| `performance_clock.h` | The performance counter, its frequency and the system time at one moment |
| `probes.h` | The probe report ([docs/undocumented-interfaces.md](docs/undocumented-interfaces.md#probes)); run it on a worker |
| `string_table.h` | Resource strings without `LoadStringW`: `qi.exe` cannot import user32 |
| `threads.h` | Thread names, listing, start modules, priority, waits and termination, kernel events. Only `src/workers` starts threads |
| `stack_capture.h` | Another thread's stack ([below](#stack-capture)) |
| `console_control.h` | Console control events; the handler's destructor waits for running handler calls |
| `console_output.h` | Text to a console, or UTF-8 to a file or pipe ([below](#standard-streams)) |
| `character_kind.h` | Whether a character is a letter, a mark or a digit of any script (`icu.dll`, loaded on first use) |
| `text.h` | UTF-8 conversion, strict or with U+FFFD for invalid input, ordinal comparison without case, and the invariant upper-case table of every UTF-16 code unit |
| `processes.h` | Process list, system counters, `ProcessHandle` and `QueryNtImagePath`, the NT path of the file the kernel created a process from. `AccountNameOfSid` can block on a domain controller |
| `process_command_line.h` | A running process's command line, through a `ProcessHandle` |
| `modules.h` | A process's loader lists, image and mapped-view regions and image flags, and the kernel drivers ([docs/undocumented-interfaces.md](docs/undocumented-interfaces.md#reading-another-process)). Each blocks: call it from a worker. A load reason is a `LoadReason` (`values.h`), mapped from the system's value; a value outside 0 to 9 is `kUnknown` |
| `handles.h` | The system handle table, the object types, `DuplicatedHandle` (another process's handle, opened with `ProcessAccess::kDuplicateHandles`), `ObjectNameQuery` and `DeviceNameQuery` (no allocation or lock in `Run`, for the terminable worker; block on pending synchronous I/O), key names, and the targets of process, thread and token handles |
| `symbols.h` | The symbol DLLs of a folder, the name of an address, and the address of an export of this process ([docs/symbols.md](docs/symbols.md#symbol-session)) |
| `https_get.h` | `HttpsGet`, the symbol downloads' GET ([docs/symbols.md](docs/symbols.md#https-get)) |
| `private_folder.h` | `PrivateFolder` and `PrivateFile`, the symbol cache's folder and files ([docs/private-folders.md](docs/private-folders.md)) |
| `kits_feedback.h` | The Windows Kits feedback setting ([docs/symbols.md](docs/symbols.md#windows-kits-feedback-setting)) |
| `loader_rules.h` | Where the process loads DLLs from ([docs/symbols.md](docs/symbols.md#loader-rules)); called first in each entry point |
| `services.h` | The active Win32 services this process may query, with their processes |
| `restart_event.h` | The wait for an elevated instance ([below](#restart-event)) |
| `values.h` | The value types the queries return, with no query: the one native header the model libraries include |
| `devices.h` | Drive devices, volume devices with their drive types, the Windows directory, the user SID and file identity; used by [`src/paths`](../paths/README.md) |
| `open_file.h` | `OpenFile`: one open of a file that others can still write, replace and delete, or only read (`Sharing::kRead`), for its bytes, its identity, its name on the volume and its signature |
| `process_image.h` | A process's main image base (`PEB.ImageBaseAddress`), reads of its memory, the region at an address (`VirtualQueryEx`) and its secure and ending flags (`QueryProcessFlags`), for the image comparison. `QueryProcessFlags` fails on a short reply or one whose process ID is not the handle's |
| `signatures.h` | What Windows reports of a file's signature ([docs/signatures.md](docs/signatures.md)) |
| `compression.h` | `Compressor` and `Decompressor`: XPRESS with Huffman coding through the Compression API's buffer mode (a load-time `cabinet` import, documented since Windows 8, no probe). `Decompress` writes into a buffer of the size the caller expects and refuses any other. Damaged input can give other bytes without an error: compare a hash first |
| `sha256.h` | `DigestOf`: the SHA-256 of bytes in memory |
| `known_folder.h` | The user's local application data folder and profile folder ([docs/files.md](docs/files.md)) |
| `run_user.h` | `RunUser`, `ProcessRunUser`, `CheckFolderOfUser`: where a run as administrator may create a folder ([docs/files.md](docs/files.md)) |
| `files.h`, `folders.h`, `replacing_file.h` | File and folder access, with the links its opens refuse ([docs/files.md](docs/files.md)) |
| `endpoints.h` | The TCP and UDP endpoint tables, owner modules, the `Winsock` owner and the name lookups ([below](#endpoint-tables)) |
| `system_totals.h` | The physical disks' performance counters and the network interfaces' octet counters ([below](#system-totals)) |

## Topics

| Document | Contents |
|---|---|
| [Symbol session and downloads](docs/symbols.md) | `SymbolSession`, the Windows Kits feedback setting, the loader rules both programs apply first, `HttpsGet` |
| [Files and folders](docs/files.md) | The links an open refuses, access through a held folder, `ReplacingFile`, `HeldDirectory`, the user's folders, file identity |
| [Private folders](docs/private-folders.md) | `PrivateFolder`: who may write in the symbol cache, and what an elevated run creates |
| [Signatures](docs/signatures.md) | `ReadSignature`: the file's signature, catalogs, trusted roots and network use |
| [ETW calls](docs/etw.md) | Session start and stop, trace processing, stacks and state requests |
| [Undocumented interfaces](docs/undocumented-interfaces.md) | Resolution, probes, layout tables per build, decoders, reads of another process |
| [Tests](docs/testing.md) | What each test area guards, the fixtures and `scripts\native-lane.ps1` |

## Stack capture

`MakeStackCapture` returns the `StackCapture` for this process. A caller reports the `Result` it
gets, frames or error, and never checks which implementation it holds.

| Implementation | Chosen for | `Capture`, `CaptureById` |
|---|---|---|
| `StackWalker` | An ARM64 build; an x64 build on an x64 host or after a failed probe | The frames, read with no allocation or lock while the thread is suspended ([workers README](../workers/README.md#survivor-stacks)) |
| `UnavailableStackCapture` | An x64 build on an ARM64 host | `ERROR_NOT_SUPPORTED` with the operation "stack capture unavailable under emulation; use the ARM64 build". Suspends nothing; the error allocates |

The probe reads the host machine once per process with `IsWow64Process2` (`QueryOsMachine`): x64
emulation is not WOW64, so the native machine is the only part that differs (Documented, "How
emulation works on Arm"). `Workers` runs the probe at construction and logs a failure at WARN.
Under x64 emulation the walk stops after two ntdll frames, and capturing a thread that held the
heap lock hung the test process (both Observed on the hosted `windows-11-arm` runner; cause of
the short walk assumed: the x64 unwind cannot walk the ARM64X ntdll; the hang not analyzed).

## Endpoint tables

`ReadEndpointTable` reads one of four tables: `GetExtendedTcpTable` with `TCP_TABLE_OWNER_MODULE_ALL`
or `GetExtendedUdpTable` with `UDP_TABLE_OWNER_MODULE`, for IPv4 or IPv6. These calls, the owner
lookups, `GetNameInfoW` and `DnsQueryEx` are documented: static imports, no probe.

- The buffer is a `std::vector<std::byte>`, whose allocation meets the rows' alignment
  (`static_assert`). On `ERROR_INSUFFICIENT_BUFFER` it grows to the size the call reports plus an
  eighth, since the table can grow before the next call, up to 64 MiB. `EndpointTable::calls`
  counts the calls.
- The decoders (`src/endpoint_decoders.h`) copy each row out of the reply; a reply shorter than its
  header, or whose row count passes its end, fails with `ERROR_INVALID_DATA`.
- `ReadOwnerModule` rebuilds the row with its `OwningModuleInfo` and calls `GetOwnerModuleFrom*Entry`
  (`TCPIP_OWNER_MODULE_INFO_BASIC`). The two names must end inside the buffer.
- `LookUpHostName` (`NI_NAMEREQD`) cannot be canceled and can send a NetBIOS request to the address
  itself, so callers use it for own-network addresses only. `PortServiceName` passes no host buffer,
  so it reads the local services database only (assumed: not measured). Both need a started
  `Winsock`.
- `QueryDnsHostName` sends one PTR query through `DnsQueryEx` and waits for its callback, a bound or a
  stop token. After `DnsCancelQuery` it still waits for the callback, since the query writes to the
  caller's frame until then. Its options:

| Option | Effect |
|---|---|
| `DNS_QUERY_NO_NETBT` | No NetBIOS (Documented) |
| `DNS_QUERY_NO_MULTICAST` | No LLMNR or mDNS (assumed from the name: Microsoft lists the value without a description) |
| `DNS_QUERY_TREAT_AS_FQDN` | No DNS suffix of this computer is added (Documented) |
| `DNS_QUERY_DISABLE_IDN_ENCODING` | An `xn--` name is treated as ASCII (Documented); that the answer keeps it is not measured |
| `DNS_QUERY_NO_HOSTS_FILE` not set | The hosts file is read (Documented); that its entries answer a PTR query is not measured |

## System totals

`system_totals.h` reads the inputs of the Processes tab's Disk and Network totals through documented
calls, with no elevation and no probe (`cfgmgr32` and `iphlpapi` imports).

- `DiskCounters` keeps the list of present `GUID_DEVINTERFACE_DISK` interfaces, not handles, so a
  removable disk can be ejected between reads. It lists them on the first `Read` and once
  `kDiskRelist` (10 s) has passed, so an added or removed disk shows. Each `Read` opens each listed
  disk with access 0 and `FILE_SHARE_READ | FILE_SHARE_WRITE`, sends `IOCTL_DISK_PERFORMANCE` and
  closes it, returning `IdleTime` and `QueryTime` with the interface path as the disk's identity.
  A disk that fails to open or read is left out of that read and does not start a listing; only a
  failed listing is an error.
- `WindowsDiskDevices` is the listing and per-disk read behind the `DiskDevices` seam
  (`CM_Get_Device_Interface_ListW`, its buffer grown on `CR_BUFFER_SMALL`, a failure reported as the
  Win32 code `CM_MapCrToWin32Err` gives with the `CONFIGRET` in the text). `DiskCountersTest` runs
  `DiskCounters` over a scripted one.
- `ReadAdapters` copies each `GetIfTable2` row (`wil::unique_mib_iftable` releases the table): LUID,
  octets each way, type, up, connected, and the hardware and filter flags. The table has one row per
  filter layer as well as per adapter; the snapshot's delta selects the rows. A call takes about
  4 ms (measured on a test host with 138 rows), so it runs on the ambient worker.

## Standard streams

`WriteStandardLine` writes a line that can hold text QInternals did not choose:

| `LineKind` | Console | File or pipe |
|---|---|---|
| `kText` | Hidden characters as marks (`VisibleText`, `common`) | The same |
| `kCsv` | The same | Exact |

`WriteStandard` writes its text as given, for a line that is already clean. An unpaired surrogate
becomes U+FFFD in a file or pipe: a file name can hold one, and it must not end the output.

## Restart event

`RestartEvent::Create` makes a manual-reset event, `Local\QInternals.Restart.<32 random hexadecimal
digits>`. The elevated instance gets the digits on its command line and sets the event once its
window shows. With over-the-shoulder elevation that instance runs as another account, which the
default security descriptor refuses, so the event's own (`D:P(A;;0x2;;;BA)`) lets Administrators set
it and grants nothing else.

A process of the event's owner can rewrite that descriptor and set the event early: the old window
then closes before the new one shows. `SignalRestart` accepts 32 hexadecimal digits only and adds
the prefix itself, so a command line can lead an elevated instance to set another event only through
an object-namespace link planted under that exact name. It reads nothing and waits for nothing.

## Owner types

Every resource has one owner, chosen by the API that returns it. A call site checks the failure
value its API returns.

| API | Owner | Failure value |
|---|---|---|
| `OpenProcess`, `OpenThread`, `OpenProcessToken`, `CreateEventW`, `CreateFileMappingW` | `wil::unique_handle` | null |
| `CreateFileW` | `wil::unique_hfile` | `INVALID_HANDLE_VALUE` |
| `GetIfTable2` | `wil::unique_mib_iftable`: `FreeMibTable` | null |
| `CreateToolhelp32Snapshot` | `wil::unique_tool_help_snapshot` | `INVALID_HANDLE_VALUE` |
| `FindFirstFileExW` | `wil::unique_hfind` | `INVALID_HANDLE_VALUE` |
| `CryptCATAdminAcquireContext2` | `wil::unique_hcatadmin` | null |
| `CryptCATAdminEnumCatalogFromHash` | `SystemCatalogs` (`signatures.cpp`): `CryptCATAdminReleaseCatalogContext` with its admin context | null |
| `WinVerifyTrust` (`WTD_STATEACTION_VERIFY`) | `wil::unique_wintrust_data`: `WTD_STATEACTION_CLOSE` | null state handle |
| `RegOpenKeyExW` | `wil::unique_hkey` | null |
| `GetModuleHandleExW` (adds a reference) | `wil::unique_hmodule` | null |
| `MapViewOfFile` | `wil::unique_mapview_ptr<void>` | null |
| `LocalAlloc` and APIs that return `LocalFree` memory | `wil::unique_hlocal` | null |
| `OpenSCManagerW`, `OpenServiceW` | `wil::unique_schandle` | null |
| `StartTraceW` | `EtwSession`: stops the session (`ControlTraceW`) | 0 |
| `OpenTraceW` | `EtwTrace`: `CloseTrace` | `INVALID_PROCESSTRACE_HANDLE` (all bits set) |

A class in a public header cannot hold a WIL type: `ProcessHandle`, `KernelEvent`, `RestartEvent`
and `OwnedThreadHandle` keep the handle and close it in their destructors.

`wil::unique_handle` and `wil::unique_hfile` both treat null and `INVALID_HANDLE_VALUE` as empty, so
neither releases a failed call's result; a `ptr == nullptr` check on a `CreateFileW` result still
misses the failure. Only this library and its tests create ETW handles: `src/etw_owner_access.h`
wraps one in its owner.

`OwnersTest` checks a failed call of `OpenProcess`, `CreateFileW`, `RegOpenKeyExW`,
`GetModuleHandleExW`, `MapViewOfFile` and `OpenServiceW`; for `CreateToolhelp32Snapshot` and the ETW
owners it checks the failure value without a failed call, and for `OpenThread`, `OpenProcessToken`,
`CreateEventW` and `FindFirstFileExW` nothing. It cannot tell the two HANDLE owners apart. The
`HMODULE`, `HLOCAL` and service owners have no handle count to check after release.

Core targets compile with `NOUSER`, under which WIL's `wil/resource.h` does not compile as
shipped: it declares its window owners whenever `winuser.h` defined `_WINUSER_`, which
`winuser.h` does under `NOUSER` too. `qi_apply_core_definitions` (`cmake/QiFlags.cmake`) defines
`__WIL__WINUSER_` and `RESOURCE_SUPPRESS_STL` so the block is skipped. `RESOURCE_SUPPRESS_STL`
also removes every `wil::shared_*` and `wil::weak_*` owner from core targets. COM headers
(`combaseapi.h`) do not compile under `NOUSER`, so `wil::com_ptr` and the COM initialization
owner are not available in a core target.

## Scoped token state

`ScopedPrivilege::Enable` adjusts the calling thread's impersonation token when the thread has
one, otherwise the process token. The destructor restores the privilege's earlier state in that
token, so it can run on any thread. A token without the privilege fails with
`ERROR_NOT_ALL_ASSIGNED`: `AdjustTokenPrivileges` reports that through `GetLastError` while
returning success.

Scopes in one token must end in reverse order: each restores the state it found, so an outer scope
that ends first disables the privilege under an inner one. The process token has one scope per
privilege, held by the program's entry point for the process life (`SeDebugPrivilege`).
`qinternals.exe` enables `SeDebugPrivilege` in its start-up task, and `qi.exe` in the start-up of
`qi handles`, `qi modules` and `qi network` (not `--version`), so an elevated run opens processes
whose security descriptor does not admit Administrators and reads the kernel drivers' bases. An
unelevated token does not hold it: `qi modules` then lists what `PROCESS_QUERY_LIMITED_INFORMATION`
and `PROCESS_VM_READ` reach. A narrower
scope runs inside a `ScopedImpersonation` on its own thread.

`ScopedImpersonation::Self` gives the calling thread a copy of the process token
(`ImpersonateSelf`), so a `ScopedPrivilege` inside it changes that thread only.
`RevertToSelf` acts on the calling thread, so the object must be destroyed on the thread that
created it; destruction on another thread terminates the process. Nesting is not supported:
the inner revert ends the outer impersonation.

There is no WOW64 redirection scope: file system redirection applies to 32-bit processes, and
QInternals ships x64 and ARM64 builds only.

## Tests

| Executable | ctest label | Needs |
|---|---|---|
| `qi_native_test` | none | Standard user |
| `qi_native_native_access_test` | `native-access` | Standard user |
| `qi_native_online_test` | `online` | The Internet; neither the gate nor CI runs it |
| `qi_native_admin_test` | `admin` | Elevated; a file symbolic link needs no developer mode there |

What each area guards: [docs/testing.md](docs/testing.md).
