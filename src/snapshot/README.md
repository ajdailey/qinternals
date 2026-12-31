# snapshot

Process, system, handle, module and endpoint snapshots: the process list with its pseudo rows,
parents and deltas, the requested per-process columns through one cached handle per process, the
system counters, the system handle table joined with the process list, each process's images and
mapped views, and the TCP and UDP endpoints with their processes. A core library over `native`,
`workers`, `paths` and `pe`. It starts no thread; its callers run it on `Workers` (the ambient task
in `history`, the handle and module searches and `NetworkService` in `services`).

The `snapshot_model` library (`model/include`) holds the snapshot values (`process_snapshot.h`,
`system_snapshot.h`, `module_snapshot.h`, `endpoint_snapshot.h`), the arranged rows
(`arranged_rows.h`, with `column_layout.h`, `network_columns.h`, `column_choice.h`, `highlight.h`,
`dotnet.h`, `file_facts_map.h`, `heatmap.h` and `process_activity.h`) and the `GuiResources` seam
(`gui_resources.h`). Controllers and `ui` reach it through `services`; of `native` it includes only
the value-only `qi/native/values.h`. The snapshotters and sources are in `include`, which
`services`, lower layers and the `qinternals` program link.

## Sources

Each source is a seam with one implementation per case, chosen once from the probe report
(`Choose*`); tests substitute fakes. An `Unavailable` source fails every call with
`ERROR_NOT_SUPPORTED`: "unavailable on this Windows build" with the probe's reason, or, from
`UnavailableGuiResources`, "unavailable in this program".

| Seam | Implementations | Chosen by the probe |
|---|---|---|
| `ProcessList` | `NtProcessList` (`SystemProcessInformation`, then `GetSystemTimes`), `ToolhelpProcessList` (Toolhelp32, then per-process documented calls) | `kSystemProcessProbe` |
| `HandleTable` | `NtHandleTable` (`SystemExtendedHandleInformation`), `UnavailableHandleTable` | `kHandleTableProbe` |
| `ProcessorSource` | `NtProcessorSource` (`SystemProcessorPerformanceInformation` and `SystemInterruptInformation`), `UnavailableProcessorSource` | `kProcessorCountersProbe` |
| `SystemIoSource` | `NtSystemIoSource` (`SystemPerformanceInformation`), `UnavailableSystemIoSource` | `kSystemPerformanceProbe` |
| `DiskSource` | `NativeDiskSource` (`native::DiskCounters`: `IOCTL_DISK_PERFORMANCE` per physical disk), `UnavailableDiskSource` | - (documented calls: the program always makes the native one; test fixtures use the unavailable one) |
| `AdapterSource` | `NativeAdapterSource` (`native::ReadAdapters`: `GetIfTable2`), `UnavailableAdapterSource` | - (as `DiskSource`) |
| `ProcessOpener` | `NativeProcessOpener` (`OpenProcess`) | - |
| `GuiResources` | `ui::Win32GuiResources` (`GetGuiResources`), `UnavailableGuiResources` (`ERROR_NOT_SUPPORTED`) | - (the program: the call is in `user32`, which no core library imports) |
| `ServiceList` | `NativeServiceList` (`EnumServicesStatusExW`) | - |
| `LoaderWalk` | `PebLoaderWalk` (PEB and PEB32 loader lists), `RegionOnlyLoaderWalk` (fails the list, so rows come from the region walk) | `kPebLoader64Probe` |
| `ImageFlags` | `NtImageFlags` (`MemoryImageInformation`), `UnavailableImageFlags` | `kImageInformationProbe` |
| `HeaderReader` | `FileHeaderReader` (`pe::ParseHeaders` over the first 8 KiB) | - |
| `KernelDriverList` | `NativeKernelDriverList` (`native::ReadKernelDrivers`) | - |
| `SystemViews` | `RundownSystemViews` (`etw::MapFileRundown` over `etw::MakeMapFileRundownRun`), `UnavailableSystemViews` | - (`ChooseSystemViews`: the rundown when this process is elevated) |
| `ImageExports` | `FileImageExports` (the headers and export directory of a file on a local drive) | - |

`NativeDiskSource` and `NativeAdapterSource` log a failed read at WARN and the next successful one
at INFO, nothing per tick.

`ChooseProcessList` takes `ToolhelpProcessList` when the probe of the `SystemProcessInformation`
(class 5) layout is unavailable or absent, appends "; process list from Toolhelp32" to that probe's
reason in the report, and logs the choice at INFO. Without the processor counters the process
snapshot has no Interrupts row and the system snapshot no per-processor or interrupt figures.

### Toolhelp32 list

`ToolhelpProcessList` reads PID, parent PID, image name and thread count from
`CreateToolhelp32Snapshot`, then opens each process through the handle cache
(`ProcessHandleCache::OpenByPid`) for its create time and counters:

| Field | Source |
|---|---|
| Key create time | `GetProcessTimes`; 0 when the open fails |
| Kernel and user time, memory, handle count, I/O | `GetProcessTimes`, `GetProcessMemoryInfo`, `GetProcessHandleCount`, `GetProcessIoCounters`; nullopt when the open or the call fails |
| Private working set, virtual size, session, base priority | Always nullopt |
| Idle (PID 0) | Kernel time is `GetSystemTimes`' idle time |

An open process handle keeps its PID from reuse (Community), so a PID whose handle the cache held
before the listing names the listed process. A new open can name a process that took the PID after
the listing. When any open in a `Take` is new, `Take` therefore reads a second listing while holding
the new handles: each newly opened row takes its name, parent PID and thread count from it, and a
row whose PID it lacks (the process exited) is left out. No wall-clock time is compared: a create
time is not adjusted when the system clock is set back (assumed).

A failed open is retried on every `Take`: an unelevated token pays one refused `OpenProcess` per
inaccessible process per tick. On the Toolhelp32 list, a process that cannot be opened has create
time 0, so a second one that takes its PID between two snapshots reads as the same process.

## Process snapshot

`ProcessSnapshotter::Take(columns, stop)` returns rows sorted by `ProcessKey` (PID and create
time). Every field but the requested columns comes from the process list. The class 5 list fills
every counter with no per-process query, so protected processes get their counters too; the
Toolhelp32 list leaves the counters it cannot read nullopt.

The Idle row (PID 0) is the list's PID 0 entry, whose kernel time is the idle time. The Interrupts
row (`kInterruptsPid`), under System (PID 4), sums DPC and interrupt time and counts over the
processor counters. Both carry an empty name, which the presentation supplies.

A row's `parent` is the row of its parent PID only when that process was created no later than
the row: a creator that exited may have its PID reused. A create time of 0 (a Toolhelp32 row not
opened) gives no order, so such a row links to no parent and no row links to it: it and its children
show as roots. A parent PID of 4 always links to System, which never exits. Idle and System are
roots: System's parent PID is 0, which names no process.

`cpu_percent` is the row's kernel plus user time since the previous snapshot over the system's
(`GetSystemTimes` kernel plus user, idle included), so 100 is every logical processor busy. It is
clamped at 100, since `GetSystemTimes` may cover one processor group while process times cover all
(not verified). `io_bytes_per_second` is read, write and other bytes since the previous snapshot
over the elapsed time. Both are nullopt, never 0, for a key the previous snapshot lacks (the first
snapshot, a new process) or a counter either snapshot lacks. `GetSystemTimes` and process times
advance on the clock tick (15.6 ms by default): two snapshots inside one tick read equal system
times, and `cpu_percent` stays unknown. `io_bytes_per_second` divides by the steady clock's elapsed
time and is known.

`Take` runs one call at a time. `ResolveAccounts` and `RunAccountLookups` may run beside it.
`ReleaseHandles` must run after the last `Take`, which would reopen what it closes: the ambient task
calls it in shutdown step 5, after the step-3 join.

`Diff` lists added, exited and changed keys; a row with any field different is changed.

## Columns and the handle cache

A `Column` needs a query the process list does not answer: one of the process itself, or, for
`kServices`, one read of the service control manager for every row. It runs only while the column is
requested, for every process and System, not for Idle and Interrupts. A failed open or query is the
column's error; the row stays.

| Column | Query | Read |
|---|---|---|
| `kUser` | `OpenProcessToken`, `GetTokenInformation(TokenUser)`; the account name looked up per SID | SID once per key |
| `kImagePath` | `QueryFullProcessImageNameW`, Win32 form | Once per key: a rename of the running file does not show. A file check reads the path again ([enrich README](../enrich/README.md#the-file-of-a-request)) |
| `kGuiObjects` | `GuiResources::Counts` on the cached handle | Each snapshot |
| `kJob` | `IsProcessInJob` for any job | Each snapshot: a process can join a job later |
| `kPackage` | `GetPackageFullName`; empty for a process without a package | Once per key |
| `kProtection` | `GetProcessInformation(ProcessProtectionLevelInfo)` | Once per key |
| `kServices` | `ServiceList::Active`: the active Win32 services, matched by PID | One read for every row, each snapshot; opens no process |

A row's `suspended` needs no column: the class 5 list reads it from the thread records of its one
call (every thread waiting, suspended). It is nullopt from the Toolhelp32 list.

`EnumServicesStatusExW` leaves out, with no error, a service this process may not query
(Documented), so a run without administrator rights can show a process that hosts only such services
as hosting none.

`GetGuiResources` needs a process of the caller's session (Documented): `Win32GuiResources`
compares the row's session first and gives another session's process `kErrorOtherSession` without
the call.

A failed open is also the row's `open_error`, which tells its `ERROR_INVALID_PARAMETER` (the process
exited) from a query's.

`ProcessHandleCache` keeps one handle per key, opened with `PROCESS_QUERY_LIMITED_INFORMATION` on
first need (`PROCESS_VM_READ` added only for a caller that asks), and drops it when the key leaves
the snapshot. Each open is checked against the key's create time: a PID reused between the snapshot
and the open fails with `ERROR_INVALID_PARAMETER` instead of reading the new process. A failed open
(access denied, a protected process, a reused PID) is recorded per key and access and returned on
every later call without another open. `Retain` and `Clear` release handles outside the cache's
lock; a caller holding a `shared_ptr` keeps its handle until it lets go.

A process whose object an open handle keeps after it exits is not in either process list
(Community), so its key leaves the snapshot and the cache closes the handle.

`Take` never looks up an account name: `LookupAccountSidW` can wait on a domain controller.
`AccountNames` queues an unknown SID and its row's name is nullopt (pending). `RunAccountLookups`,
the loop of the `qi-sid` thread (`Workers::DedicatedAbandonable`, started by `history`'s
`AmbientRefresh`), looks queued SIDs up, and the next snapshot carries the name or the lookup's
error. A lookup that throws is that SID's failure, and the loop goes on. A lookup cannot be
canceled: one blocked at shutdown is left to end with the process (workers README, "Abandonable
threads"). Names are kept for the life of the program. `WaitFor` queues a SID and waits for its
result until a stop token is requested: the handle search's token names (`services`).

The lookup covers every process's user, also with the User column hidden; on a domain member Windows
can send it to a domain controller (Documented).

## Handle snapshot

`HandleSnapshotter::Take` reads the handle table, then the process list. Each `HandleRow` carries
the holder's `ProcessKey`, the handle value, object address, granted access, type index and
attributes, sorted by PID and handle value; `processes` holds one entry per PID, the newest when a
PID is listed twice. A row whose PID the list lacks (the holder exited between the two reads) is
not `listed` and has create time 0; a row of the Toolhelp32 list can be `listed` with create time 0.
The rows of a PID whose process was created between the two reads are not `listed` either: they can
be of the process that had the PID before. The table buffer starts at 1 MiB and
grows on `STATUS_INFO_LENGTH_MISMATCH` up to 256 MiB, about 6.7 million
handles; past that `Take` fails with that status. `Take` may run on several threads at once: the
process lists keep no state of their own, and the handle cache serves the Toolhelp32 list's opens.
Names are read by `src/names`.

## Module snapshot

`ModuleSnapshotter::TakeModules(scope, stop)` lists, for each process of the scope (a PID, a name
prefix, or all), its image and mapped-view allocations:

1. The region walk (`native::ReadMappedRegions`) on a handle opened with
   `PROCESS_QUERY_LIMITED_INFORMATION` alone, through the handle cache: a PID reused since the
   process list fails the open as an exited process. Without `PROCESS_VM_READ` the walk also reads
   protected processes other than System (Observed on 26300, elevated, 17 of 18). A process whose
   open or walk fails has no rows and its `ModuleProcess::failure`. A walk cut at its
   [limits](../native/docs/undocumented-interfaces.md#reading-another-process) keeps its rows, with
   a failure that says so. Past 1 GiB of rows in all, a process has none, with that failure (1,000
   processes with 300 modules each take some 400 MiB).
2. The loader lists (`LoaderWalk`), joined by base: an image in both lists of a WOW64 process is one
   `LoaderMembership::kBoth` row with the native entry's fields. An image whose NT path is the one
   the kernel created the process from (`native::QueryNtImagePath`) is the main image
   (`ModuleRow::main_image`); the loader list, which the process writes, does not decide it. That
   path is read before and after the walk; when they differ, the process renamed its file, and the
   walk runs once more. When they still differ, no row is the main image, and an image row named by
   either is `ModuleRow::main_image_unidentified`. When a read gave a path and no row is either (a
   rename away and back, one read failing), so is each image row whose file has the identity of a
   file a read names (`paths::Identify`, never on a share), and the image row at the PEB's base
   (`native::LoaderLists::image_base`), which the process writes. A loader entry no allocation holds
   (loaded or unloaded between the walks) is a row too.
3. Each image's file headers (`pe::ParseHeaders` over its first 8 KiB, read through
   `\\?\GLOBALROOT` and the NT path), once per file per snapshot: the preferred base, the
   architecture, and the relocation (none, ASLR, or forced when the file lacks
   `IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE`). A file on a share ([`paths::OnShare`](../paths/README.md#shares))
   is read only with `ModuleScope::share_headers`, since its server can hold the call without end. Otherwise its
   relocation is unknown, and its architecture too unless the WOW64 list gives it. An image without an
   NT path is read by its loader path, which the process writes, only on a local drive
   (`native::OnLocalDrive`) and under `\\?\`, so `CON.dll` is a file, whatever the scope. A path not
   on a share whose links lead to one is opened, and then not read, as is one whose final path cannot
   be read in the DOS, volume GUID or NT form.

`ReleaseHandles` closes the cached process handles; it may run beside `TakeModules`.

A mapped view without a file name (a pagefile-backed section) is left out. An image in no loader
list that `ImageFlags` reports mapped not executable is an image-resource mapping
(`LOAD_LIBRARY_AS_IMAGE_RESOURCE`); with `UnavailableImageFlags` no row is marked.

`ModuleRow::loader_reason` says why the load count, load reason and load time are empty:

| Reason | When |
|---|---|
| `kNotListed` | Both lists were read whole and lack the row; always for a mapped view |
| `kProtected` | A protected process refused `PROCESS_VM_READ` (no source without a driver gives these fields) |
| `kAccessDenied` | Another process refused `PROCESS_VM_READ` |
| `kUnavailable` | `RegionOnlyLoaderWalk`, or no loader row for the build |
| `kIncomplete` | A list read ended at a cycle, at 16,384 entries or 8 MiB of names, or changed twice in a row |
| `kFailed` | Any other failure, or `PROCESS_VM_READ` refused with the protection level unread; the error in `loader_detail` |

A protected process lists the images and views of its region walk. System (PID 4) lists the
kernel drivers (`KernelDriverList`), each sized by its file's `SizeOfImage`, and its named user-mode
views (`SystemViews`): its region walk is refused, so they come from the
[map-file rundown](../etw/README.md#map-file-rundown), whose session is stopped and drained before
the snapshot uses its result. Each named view is a `kMapped` row, `kNotListed`, sorted with the
drivers by base; a view without a name is left out, as for every process (on 26300: `ntdll.dll`
and `vertdll.dll` under `System32` and `ntdll.dll` under `SysWOW64` have one, 37 views do not; on
20348 and 26100 the two under `System32`, 2 and 1 views do not).
The views are read only when System is in the scope. Concurrent snapshots share one rundown, and
a snapshot reuses the last rundown's views while they are younger than `ModuleScope::views_reuse`
(at most 60 s; the Modules tab's Auto-refresh passes its interval, the lower pane the process
list's update interval). A rundown that fails, or `UnavailableSystemViews` when the process is not
elevated, leaves the drivers and sets `ModuleProcess::views` to `kFailed`, with the error in
`views_failure`; an incomplete one keeps its rows and sets `kIncomplete`. A complete one that names
none of System's views, or has none, sets `kNoneNamed`, and the first one in a program run logs a
WARN with its counts. `ModuleProcess::unnamed_views` counts the views left out for want of a name.
The Modules tab's status and `qi modules` show both
([services](../services/docs/module-service.md)). Under a token without administrator rights every
base is 0 (242 of 242 under a UAC limited token, measured on 26300): `native::ReadKernelDrivers`
fails with `ERROR_PRIVILEGE_NOT_HELD`, and System has no rows, its failure and `drivers_withheld`. A
single base of 0 among others gives a row without a path or a relocation.

## Endpoint snapshot

`EndpointSnapshotter::Take(stop)` reads the four tables through `EndpointSource`
(`SystemEndpointSource`: [native](../native/README.md#endpoint-tables)). A table that fails is
recorded in `EndpointSnapshot::failures` and its rows are absent; the other tables still show. Rows
are sorted by `IdOf` (key, then creation time). `Take` may run on several threads at once, and fails
only when `stop` is requested.

- Owner: each row's PID joins one process list read per snapshot (`ProcessList`, as the probe report
  chooses it): of that PID's processes, the newest created at or before the socket. None is
  `owner_exited`: the socket outlived its process, whose PID is free or reused. PID 0 has no owner.
  A failed list leaves every owner empty and sets `owners_failure`.
- `TIME_WAIT` owner: a `TIME_WAIT` row reads PID 0. When `SameSocket` pairs it with a connection
  row of the snapshotter's previous snapshot and that row's owner is in this snapshot's process
  list, it takes that row's PID, owner, process name and service, so a PID or process filter keeps
  an active close. It keeps PID 0 with no earlier row (the first snapshot, a one-shot `Take`, the
  first after `ForgetConnections`, which a watch calls when it starts and stops) and when the owner
  has exited, so a reused PID never shows it under another process. A `Take` running across
  `ForgetConnections` keeps none of its connection rows. A table that fails keeps its connection
  rows of the snapshot before for the next one.
- Service: the owner module's name, looked up once for a socket (`IdOf`) absent from the snapshot
  before and kept while the socket stays. A failed lookup, such as another account's process
  without administrator rights, leaves it empty and is not repeated while the socket stays.
- Port names: each port's service name looked up once for the snapshotter's life, in `port_names`.

`endpoint_snapshot.h` also holds `AddressText` (the RFC 5952 form, without brackets),
`IsLookedUp`, which refuses every unspecified and loopback address (the lookups in `enrich` and the
controllers follow it), `IsOwnNetwork`, which decides by range whether a name lookup can ask the
address itself, and `IsLoopback` (127.0.0.0/8, `::1`, IPv4-mapped 127.0.0.0/8), which keeps
loopback traffic out of a process's Network rate.

### Diff key

`KeyOf` and `SameSocket` are the one place that decides which rows of two snapshots are one
endpoint.

| Rule | Function | Effect |
|---|---|---|
| Key: protocol, local and remote address and port; the PID for a listener and a UDP socket only | `KeyOf` | A TCP state change is a changed row. A connection's `TIME_WAIT` row reads PID 0 and creation time 0 (Observed) and pairs with its connection's row as changed. Two connections never hold one four-tuple at once: a connection on a four-tuple in `TIME_WAIT` is refused (10048) |
| Both creation times known and different, or a `TIME_WAIT` row followed by a row in another state | `SameSocket`, in both of `Diff`'s pairing passes | Another socket under the key: closed, then new |

The creation time is the row's `liCreateTimestamp` (Observed):

- TCP: the socket's creation time (within 0.1 ms for the client sockets measured), constant across
  states; 0 in `TIME_WAIT`.
- UDP: two sockets created under 1 ms apart read one value, so one key can hold equal creation
  times.

`Diff(prev, next)` merges the two sorted lists into added, closed and changed rows (`EndpointId`).
One key can hold several sockets at once, such as UDP sockets sharing a port with `SO_REUSEADDR`:
the rows of a key pair by equal creation time first, then a row of unknown time with the first
unpaired row on the other side. Two sockets of one key with equal times share an `EndpointId`, which
a list then holds once per row. Changed means a TCP state change; a UDP row is never changed. A row
of a table that failed in either snapshot is in no list, so a table that stops reading shows no
closed rows.

## .NET check

`DotNetDetector::Detect` says whether a process runs .NET, from two pieces of evidence:

| Evidence | Form of .NET |
|---|---|
| `clr.dll` in a loader list (native or PEB32) | .NET Framework 4 |
| `coreclr.dll` in a loader list | .NET Core and later, with the runtime beside the program |
| The main image exports `DotNetRuntimeInfo` | A runtime linked into a single-file program |
| The main image exports `DotNetRuntimeDebugHeader` | Native AOT |

How often this marks a process wrongly or misses one is not measured over a broad set of programs.
Not detected: .NET Framework 2.0 to 3.5 (`mscorwks.dll`), a Native AOT runtime in a module other than
the main image, and a runtime loaded after the last check
([controllers](../controllers/docs/processes-controller.md#dotnettracker)).

The result is true, false, or an error when no evidence was found and a read failed, so a process
that refuses `PROCESS_VM_READ` is unknown, not "not .NET". The check holds a handle whose create
time matches the key while it walks the lists. It reads of the image only its headers and export
directory (at most 16 MiB), again only once the file's size or last write time differs, and no image
on a share or a mapped drive: its server
could hold the worker past the shutdown join. On a build whose WOW64 layout row is not verified, the
first check of a 32-bit process starts the 32-bit child of the layout check
([native README](../native/README.md)).

## Columns, highlights and heatmap

Values a controller holds and `Arrange` reads, with no query of their own.

`ColumnLayout` is the shown columns, left to right, with widths at 96 DPI. The Process column is
always shown. `ColumnLayout()` is the default list of thirteen: Process, PID, CPU, Memory %,
Private, Working, I/O, Disk, Network, User, GDI Objects, USER Objects, Description. New columns
append to `ProcessColumn`, whose order is the Columns dialog's, so the default is a list of its own.
`Requested` gives the snapshot columns the shown ones read, so a hidden column's query stops at the
next snapshot. `ColumnSets` are named layouts, at most 20, whose names hold at most 60 characters
and compare without case; `SaveRefusal` and `RenameRefusal` name why a set is not saved or renamed.
`NetworkLayout` is the Network tab's layout of `NetworkColumn`s, the Process column always shown;
both layouts keep their columns through `column_choice.h` (`HeldColumns`, `ChosenColumns`), so the
rules for repeats, widths and a column chosen in the dialog are one.

`Files` and `FileNeedsOf` name the columns that show a process's file: Description, Company and Version
its version resource, Verified Signer its signature. No snapshot reads them: what
[`enrich`](../enrich/README.md) found comes as a `FileFactsMap`, by process (`FileRowKey`).

`Classify` gives a row one `HighlightCategory`: the first of exiting, new, suspended, protected,
packed, packaged, job, service, .NET and own that holds and is switched on in the `HighlightPalette`. A value
not read, or whose query failed, does not put the row in its category, and `ClassifyError` names the
first failure. Whether a process runs .NET and whether its file has the sign of a packer
(`enrich::PackedSign`) are not snapshot columns: the results come with the `ArrangeRequest`
(`DotNetResults`, `FileFactsMap`). Nor are Memory %, Network and Disk: Memory % is the private
working set over `ArrangeRequest::physical_bytes`, physical memory available to Windows; Network is
the send plus receive rate and Disk the read plus write rate of the counters sessions'
`ProcessTraffic` and `ProcessDisk` (`ProcessActivity`, by PID), which the request carries.
`ArrangedRows` carries all three on to the cells. `ProcessActivity::RateOf` is 0 for a process that
began after the rate's first byte, which belongs to an earlier process with the PID; a create time
more than 60 s after the counts' own time (`published`), as after the clock is set back, is not
compared.

The palette has a switch per category and a color per category and theme, whose defaults are one
table (`kDefaults`, `highlight.cpp`). Each default color gives its theme's text a contrast of at
least 4.5 (`kTextContrast`); `DimmedText` moves the gray of a dimmed row toward black or white as
far as its fill needs for that contrast.

| Heatmap cell | Top of its scale |
|---|---|
| CPU | Every processor busy; Idle's row is not shaded, since idle time is not load |
| Private bytes, working set, Memory % | Physical memory |
| I/O | The largest rate among the rows shown |
| Network, Disk | The largest send plus receive, or read plus write, rate among the rows shown; an uncounted row, Idle and Interrupts included, is not shaded |

## Arranged rows

`Arrange` turns a snapshot into the rows the Processes tab shows (`ArrangedRows`). It is a pure
function over values and runs on a worker (`services::ProcessService::Arrange`).

| | Tree | Flat |
|---|---|---|
| Order | Children under their parent; siblings by create time, with Idle, System and Interrupts first and an unknown create time last | The column's value, names and users compared without case; a row without a value last in both directions |
| Equal values | By `ProcessKey` | By `ProcessKey`, in both directions |
| Filter | The matches and their ancestors, an ancestor that does not match dimmed and not counted | The matches |

Against the snapshot shown before, a process it lacks is new, and one that has left since keeps its
row and place, exiting; a child it leaves behind stays under it. An exiting row is not counted, and
is left out while its category is off. Pseudo rows are neither new nor exiting.

A sort by a column of the files reads `ArrangeRequest::sort_files`, which the caller can keep older
than the facts it shows, so that no answer alone moves a row. By Verified Signer, files without a
trusted signature come before the signers, by verdict. Memory % sorts as the private working set;
Network by send plus receive rate and Disk by read plus write rate. With a table, every row whose
cell is blank sorts as 0, by `ProcessKey` among themselves: a counted rate of 0, a process without
counts, and the Idle and Interrupts rows. Every rate is 0 until the session's first is known, so all
rows then stay in key order, as they do without a table. The sort values are in `sort_values.cpp`.

The filter is a case-insensitive substring of the shown name, the decimal PID, the shown user (the
SID while the account name is pending or when its lookup failed) and the image path.

Without the pseudo rows, Idle and Interrupts are left out and a child of one goes to its nearest
shown ancestor. A chain of parents of any length is walked without recursion, and every member of a
cycle of parent links becomes a root.

## System snapshot

`SystemSnapshotter::Take` reads `GetSystemTimes`, the processor counters, `GetPerformanceInfo`
(commit, physical memory, cache, pools, counts), the system I/O counters, the disks and the network
interfaces; each field is a `Result`. Five figures are deltas against the previous snapshot,
nullopt on the first:

- `cpu`: busy, kernel, and DPC plus interrupt percent.
- `processor_usage`: the same per processor; a processor whose times did not advance has a nullopt
  entry.
- `io_rates`.
- `disk_active_percent` (`DiskActivePercent`): the mean active time over the disks in both
  readings, matched by interface path, whose query time advanced: per disk 100 x (1 - idle delta /
  query delta), clamped to 0-100. A disk whose idle time moved back is left out; nullopt with no
  disk left. The mean, not the busiest disk, is Task Manager's Processes header (observed).
- `network_bytes_per_second` (`NetworkBytesPerSecond`): the in plus out octets over the elapsed
  time of the interfaces in both readings, matched by LUID, that are up, connected, a hardware
  interface and not a filter layer. `GetIfTable2` lists a hardware adapter once more per filter
  layer (138 rows on a test host), and these rules count it once and leave out virtual switch
  adapters and the loopback interface. A row whose counter moved back is left out of that tick; 0
  when no row is left.

`cpu.interrupt_percent` is DPC and interrupt time over the processors' elapsed time (kernel with
idle, plus user) as their own counters measure it: nullopt when those did not advance between the
two snapshots or the processor count changed, 0 when they advanced with no DPC or interrupt time. A
tick can fall between `GetSystemTimes` and the processor read of one snapshot, so `cpu` can be known
while `interrupt_percent` is not.

`GetSystemTimes` and the processor counters can report idle above kernel or a time lower than the
previous read (observed; the cause is unverified). `SystemCpuUsage` applies the first three rules
to two `GetSystemTimes` readings:

| Reading | Result |
|---|---|
| Idle above kernel | Clamped to kernel: all kernel time idle, busy is user time |
| A time back by at most one default clock tick (15.625 ms) per processor it covers | No change (assumed bound: per-processor times advance on the tick) |
| A larger move back, such as a counter reset | The figure is unknown |
| A DPC and interrupt delta above the processors' elapsed delta (`cpu`) or the processor's kernel delta (a `processor_usage` entry) | `interrupt_percent` is unknown, so neither figure exceeds 100; the excess comes from a processor's counters read up to a tick behind |

The processors a time covers are `logical_processors` for `GetSystemTimes`, the processor count for
the DPC and interrupt sum and one for a `processor_usage` entry. The processors' elapsed sum has no
tolerance: it must advance.

Known limit: with more than 64 logical processors, the processor counters, the per-processor
usage, the interrupt percent and the Interrupts row cover the calling thread's processor group
only, and two snapshots taken on threads in different groups of equal size give wrong
per-processor and interrupt deltas (unverified). The process list and per-process CPU cover
every group.

## Testing

| Test | Guards |
|---|---|
| `ProcessArrangementTest` | The order, filter and marking rules of `Arrange`, with a 10,000-deep chain and a parent cycle; Memory % both ways; Network and Disk both ways, with a rate of 0, no counts and the pseudo rows as one group, and all in key order before the rates are known, counts on PID 0 leaving the Idle row uncounted |
| `ProcessActivityTest` | A PID used again has no rate from the process before it; an unknown create time or first byte refuses none |
| `HeatmapTest` | Each scale, Memory %, Network's and Disk's included, and unknown or too large values |
| `ProcessHighlightTest` | Category precedence, and which columns the switched-on categories read |
| `DotNetDetectorTest`, `FileImageExportsTest` | Through fakes: each module and export that is evidence, the 32-bit list, a refused, incomplete or reused process, one read per image until the file changes, an image path not read, with its error; on this system, a system library's exports and this process |
| `HighlightPaletteTest` | The text contrast of the default colors, and of dimmed text on any fill, in both themes |
| `ColumnLayoutTest`, `NetworkLayoutTest` | The default thirteen columns, the requested columns, what the file columns need, and the rules for layouts, sets and set names; the Network tab's defaults, a chosen column at the end and the Process column kept, repeats and widths |
| `HandleCacheTest` | A reused PID never read through the old key; one open per failure; a handle in use outlives `Clear` |
| `AccountNamesTest` | A lookup that throws does not end the lookups |
| `SnapshotterTest` | Through fakes: how often each column is read, the deltas, the parent links and the diff |
| `GuiResourcesTest` | `UnavailableGuiResources` leaves every row in place with an error (`ui` tests the Win32 one) |
| `ProcessSnapshotTest` | On this system: both process lists against the documented calls and each other; no process handle leaked or kept after its process exits |
| `ProcessStateTest` | The job, package and protection columns on this system; `csrss.exe` may refuse the open |
| `ToolhelpListTest` | Through fakes: a PID reused between the listing and the open, refused opens, and the choice of list |
| `SystemTotalsTest`, `DiskActivePercentTest`, `NetworkBytesPerSecondTest` | Over planted readings: the mean of two disks, a disk in one reading only, a query time not advanced, idle above the query time (0), idle moved back, no disk; a hardware adapter beside its filter rows counted once, a virtual, a loopback, a disconnected and a down row left out, a counter moved back, no qualifying row (0); both totals in the second snapshot, and an unavailable source's error with no total |
| `SystemTotalsLiveTest` | On this system, unelevated: a disk's query time advances between two reads, and no disk handle is open after a read; the interface table has a software loopback row (type 24), which the network total leaves out, and a row up, connected, hardware and not a filter, which counts |
| `SystemSnapshotTest` | The delta rules above. Every wait is for the times to pass the previous snapshot by more than two ticks per processor, so that a later read inside the tolerance still advanced. Not tested: the `logical_processors` count `FillDeltas` passes to `SystemCpuUsage`, checked by reading |
| `HandleSnapshotTest` | This process's handle in a table grown from a one-byte buffer, with its key and name; a PID listed twice and one the list lacks; a stop request; the unavailable table's error; a process created during the reads, which has none of the rows |
| `HeaderCacheTest` | Through a fake reader: one read per file; a file on a share read only when asked; a loader path that can lead to a server or a pipe never, and a device name or a last dot read as named |
| `RowBytesTest` | The memory limit of a snapshot's rows |
| `ModuleJoinTest` | The join on made-up regions and lists: the main image by the kernel's image path, not the loader list, and none after a rename during the walk, away and back, or with one read failing, the read's file found by identity, a WOW64 image in both lists, an unjoined loader entry, a protected process, each loader reason, and the fields read from file headers; lists as long as a walk gives |
| `SystemViewsTest` | Through fakes: named views join the drivers by base as mapped rows, a nameless view is left out and counted, a failed view source keeps the drivers with `kFailed` and its error, an incomplete read keeps its rows with `kIncomplete`, a complete one that names no view, or has none, sets `kNoneNamed` and logs its counts once, the views are read only with System in scope and with the scope's `views_reuse`, and a null source is refused at construction |
| `ModuleSnapshotTest` | On this process with the fixture DLLs (`test/support/modules`): a forced relocation (x64 only), an image-resource mapping, a module loaded without its references, one renamed after it loaded; a module mapped raises the process's virtual size; through fakes, a PID reused since the process list reads nothing and withheld driver addresses fail System; the kernel drivers; a name prefix |
| `EndpointDiffTest`, `EndpointJoinTest`, `EndpointAddressTest` | The key rule (no PID for a connection), an active close to `TIME_WAIT` over IPv4 and IPv6 as one changed row, a new connection after `TIME_WAIT` as closed plus new, its creation time known or not, a state change, another creation time under a key, two sockets under one key in either order and one of them closing, UDP rows never changed, a failed table; the owner join (an exited owner, PID 0, a reused PID); `AddressText` in the RFC 5952 form, the addresses never looked up, `IsOwnNetwork` at the first and last address of each range and beside it, and `IsLoopback` |
| `EndpointSnapshotterTest` | Over a fake source: two sockets under one key in creation order whichever order the table gives, an owner lookup per socket, kept while it stays; a `TIME_WAIT` row with the owner of the connection it follows, and PID 0 with no earlier row, after `ForgetConnections`, after a `Take` across it and with its owner gone; a failed table keeping its connections |
| `EndpointLifecycleTest` | On this process's loopback sockets, no administrator rights: a TCP connection new once connected, changed once half closed, and once both ends close the client's row changed to `TIME_WAIT` under this process, every process list read and no row on the server's four-tuple, of any PID, over IPv4 and IPv6 (skipped with the reason where `::1` cannot be bound); a UDP socket new, then closed |
| `SnapshotAdminTest` (`admin`) | Needs an elevated token with `SeDebugPrivilege`: no process Toolhelp32 lists is missing from the class 5 list. It compares only processes listed both before and after, since others can start or exit between the reads. With `SeDebugPrivilege` enabled, `ntoskrnl.exe` has a base, a size and a relocation, and `csrss.exe` (protected) lists region rows marked `kProtected`. Through `ChooseSystemViews`, System lists named mapped views sorted with its drivers and `SystemViewsRead::kRead`, and the rundown's report is printed |
