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

An open handle keeps its PID from reuse. When any open in a `Take` is new, `Take` reads a second
listing while it holds the new handles: each newly opened row takes its name, parent PID and thread
count from it, and a row whose PID it lacks (the process exited) is left out.

A failed open is retried on every `Take`. A process that cannot be opened has create time 0, so a
second one that takes its PID between two snapshots reads as the same process.

## Process snapshot

`ProcessSnapshotter::Take(columns, stop)` returns rows sorted by `ProcessKey` (PID and create
time). Every field but the requested columns comes from the process list. The class 5 list fills
every counter with no per-process query, so protected processes get their counters too; the
Toolhelp32 list leaves the counters it cannot read nullopt.

The Idle row (PID 0) is the list's PID 0 entry, whose kernel time is the idle time. The Interrupts
row (`kInterruptsPid`), under System (PID 4), sums DPC and interrupt time and counts over the
processor counters. Both carry an empty name, which the presentation supplies.

A row's `parent` is the row of its parent PID only when that process was created no later than the
row, since the PID of an exited creator can be reused. A row with create time 0 has no order: it
links to no parent and no row links to it. Idle and System are roots.

`cpu_percent` is the row's kernel plus user time since the previous snapshot over the system's
(`GetSystemTimes` kernel plus user, idle included), so 100 is every logical processor busy, the most
it can be. `io_bytes_per_second` is read, write and other bytes since the previous snapshot over the
elapsed time. Both are nullopt, never 0, for a key or a counter the previous snapshot lacks.
`cpu_percent` is also nullopt when two snapshots fall inside one clock tick (15.6 ms by default).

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

`Take` never looks up an account name: `LookupAccountSidW` can wait on a domain controller.
`AccountNames` queues an unknown SID and its row's name is nullopt (pending). `RunAccountLookups`,
the loop of the `qi-sid` thread (`Workers::DedicatedAbandonable`, started by `history`'s
`AmbientRefresh`), looks queued SIDs up, and the next snapshot carries the name or the lookup's
error. A lookup cannot be canceled: one blocked at shutdown is left to end with the process
([workers README](../workers/README.md#abandonable-threads)). Names are kept for the life of the
program. `WaitFor` queues a SID and waits for its result until a stop token is requested: the handle
search's token names (`services`).

The lookup covers every process's user, also with the User column hidden; on a domain member Windows
can send it to a domain controller (Documented).

## Handle snapshot

`HandleSnapshotter::Take` reads the handle table, then the process list. Each `HandleRow` carries
the holder's `ProcessKey`, the handle value, object address, granted access, type index and
attributes, sorted by PID and handle value; `processes` holds one entry per PID, the newest when a
PID is listed twice. A row whose PID the list lacks (the holder exited between the two reads) is not
`listed` and has create time 0; a row of the Toolhelp32 list can be `listed` with create time 0. The
rows of a PID whose process was created between the two reads are not `listed` either. The table
buffer starts at 1 MiB and grows on `STATUS_INFO_LENGTH_MISMATCH` up to 256 MiB; past that `Take`
fails with that status. `Take` may run on several threads at once: the process lists keep no state
of their own, and the handle cache serves the Toolhelp32 list's opens. Names are read by
`src/names`.

## Module snapshot

`ModuleSnapshotter::TakeModules(scope, stop)` lists, for each process of the scope (a PID, a name
prefix, or all), its image and mapped-view allocations:

1. The region walk (`native::ReadMappedRegions`) on a handle opened with
   `PROCESS_QUERY_LIMITED_INFORMATION` alone, through the handle cache: a PID reused since the
   process list fails the open as an exited process. Without `PROCESS_VM_READ` the walk also reads
   protected processes other than System. A process whose open or walk fails has no rows and its
   `ModuleProcess::failure`. A walk cut at its
   [limits](../native/docs/undocumented-interfaces.md#reading-another-process) keeps its rows, with
   a failure that says so. Past 1 GiB of rows in all, a process has none, with that failure.
2. The loader lists (`LoaderWalk`), joined by base: an image in both lists of a WOW64 process is one
   `LoaderMembership::kBoth` row with the native entry's fields. An image whose NT path is the one
   the kernel created the process from (`native::QueryNtImagePath`) is the main image
   (`ModuleRow::main_image`); the loader list, which the process writes, does not decide it. That
   path is read before and after the walk; when they differ, the process renamed its file, and the
   walk runs once more. When they still differ, no row is the main image, and an image row named by
   either is `ModuleRow::main_image_unidentified`. When a read gave a path and no row is either, so
   are the image rows whose file has the identity of a file a read names (`paths::Identify`, never
   on a share) and the image row at the PEB's base (`native::LoaderLists::image_base`), which the
   process writes. A loader entry no allocation holds (loaded or unloaded between the walks) is a
   row too.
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

A protected process lists the images and views of its region walk. System (PID 4), whose region walk
is refused, lists:

- The kernel drivers (`KernelDriverList`), each sized by its file's `SizeOfImage`. Under a token
  without administrator rights Windows withholds the bases: `native::ReadKernelDrivers` fails with
  `ERROR_PRIVILEGE_NOT_HELD`, and System has no rows, its failure and `drivers_withheld`.
- Its named user-mode views (`SystemViews`), read only when System is in the scope, from the
  [map-file rundown](../etw/README.md#map-file-rundown), whose session is stopped and drained before
  the snapshot uses its result. Each is a `kMapped` row, `kNotListed`, sorted with the drivers by
  base.

Concurrent snapshots share one rundown, and a snapshot reuses the last one's views while they are
younger than `ModuleScope::views_reuse` (at most 60 s; the Modules tab's Auto-refresh passes its
interval, the lower pane the process list's update interval). `ModuleProcess::views` tells how the
read went, and `ModuleProcess::unnamed_views` counts the views left out for want of a name. The
Modules tab's status and `qi modules` show both ([services](../services/docs/module-service.md)):

| `views` | When |
|---|---|
| `kFailed` | The rundown failed, or this process is not elevated (`UnavailableSystemViews`): the drivers alone, with the error in `views_failure` |
| `kIncomplete` | The rundown was incomplete; its rows stay |
| `kNoneNamed` | A complete rundown named none of System's views, or has none |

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
- `TIME_WAIT` owner: a `TIME_WAIT` row reads PID 0. When `SameSocket` pairs it with a connection row
  of the snapshotter's previous snapshot and that row's owner is in this snapshot's process list, it
  takes that row's PID, owner, process name and service, so a PID or process filter keeps an active
  close. It keeps PID 0 with no earlier row (the first snapshot, a one-shot `Take`, the first after
  `ForgetConnections`, which a watch calls when it starts and stops) and when the owner has exited,
  so a reused PID never shows it under another process.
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

`KeyOf` and `SameSocket` decide which rows of two snapshots are one endpoint:

- The key is the protocol, the local and remote address and port, and, for a listener and a UDP
  socket only, the PID. A TCP state change is a changed row; so is a connection's `TIME_WAIT` row,
  which reads PID 0 and creation time 0.
- Rows of one key are different sockets (closed, then new) when both creation times are known and
  differ, or when a row in another state follows a `TIME_WAIT` row.

The creation time is the row's `liCreateTimestamp`. Two UDP sockets created under 1 ms apart can
have the same one.

`Diff(prev, next)` merges the two sorted lists into added, closed and changed rows (`EndpointId`).
Rows that share a key, such as UDP sockets on one port with `SO_REUSEADDR`, pair by equal creation
time first; two with equal times share an `EndpointId`, which a list then holds once per row. A UDP
row is never changed. A row of a table that failed in either snapshot is in no list, so a table that
stops reading shows no closed rows.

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
directory (at most 16 MiB), and no image on a share or a mapped drive: its server could hold the
worker past the shutdown join. On a build whose WOW64 layout row is not verified, the first check of
a 32-bit process starts the 32-bit child of the layout check ([native README](../native/README.md)).

## Columns, highlights and heatmap

Values a controller holds and `Arrange` reads, with no query of their own.

`ColumnLayout` is the shown columns, left to right, with widths at 96 DPI. The Process column is
always shown. `ColumnLayout()` is the default list of thirteen: Process, PID, CPU, Memory %,
Private, Working, I/O, Disk, Network, User, GDI Objects, USER Objects, Description. New columns
append to `ProcessColumn`, whose order is the Columns dialog's. `Requested` gives the snapshot
columns the shown ones read, so a hidden column's query stops at the next snapshot. `ColumnSets` are
named layouts, at most 20, whose names hold at most 60 characters and compare without case;
`SaveRefusal` and `RenameRefusal` name why a set is not saved or renamed. `NetworkLayout` is the
Network tab's layout of `NetworkColumn`s, the Process column always shown. Both layouts keep their
columns through `column_choice.h`.

`Files` and `FileNeedsOf` name the columns that show a process's file: Description, Company and Version
its version resource, Verified Signer its signature. No snapshot reads them: what
[`enrich`](../enrich/README.md) found comes as a `FileFactsMap`, by process (`FileRowKey`).

`Classify` gives a row one `HighlightCategory`: the first of exiting, new, suspended, protected,
packed, packaged, job, service, .NET and own that holds and is switched on in the
`HighlightPalette`. A value not read, or whose query failed, does not put the row in its category,
and `ClassifyError` names the first failure. Whether a process runs .NET and whether its file has
the sign of a packer (`enrich::PackedSign`) are not snapshot columns: the results come with the
`ArrangeRequest` (`DotNetResults`, `FileFactsMap`). Nor are Memory %, Network and Disk: Memory % is
the private working set over `ArrangeRequest::physical_bytes`, physical memory available to Windows;
Network is the send plus receive rate and Disk the read plus write rate of the counters sessions'
`ProcessTraffic` and `ProcessDisk` (`ProcessActivity`, by PID), which the request carries.
`ArrangedRows` carries all three on to the cells. `ProcessActivity::RateOf` is 0 for a process that
began after the rate's first byte, which belongs to an earlier process with the PID.

The palette has a switch per category and a color per category and theme (`kDefaults`,
`highlight.cpp`). Text on a default color, dimmed text included (`DimmedText`), has a contrast of at
least 4.5 (`kTextContrast`).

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
trusted signature come before the signers. Memory % sorts as the private working set, Network by
send plus receive rate and Disk by read plus write rate; a blank cell sorts as 0. The sort values
are in `sort_values.cpp`.

The filter is a case-insensitive substring of the shown name, the decimal PID, the shown user (the
SID while the account name is pending or when its lookup failed) and the image path.

Without the pseudo rows, a child of Idle or Interrupts goes to its nearest shown ancestor. The walk
of parents does not recurse, and every member of a cycle of parent links becomes a root.

## System snapshot

`SystemSnapshotter::Take` reads `GetSystemTimes`, the processor counters, `GetPerformanceInfo`
(commit, physical memory, cache, pools, counts), the system I/O counters, the disks and the network
interfaces; each field is a `Result`. Five figures are deltas against the previous snapshot,
nullopt on the first:

- `cpu`: busy, kernel, and DPC plus interrupt percent.
- `processor_usage`: the same per processor; a processor whose times did not advance has a nullopt
  entry.
- `io_rates`.
- `disk_active_percent` (`DiskActivePercent`): the mean active time over the disks in both readings,
  matched by interface path, whose query time advanced: per disk 100 x (1 - idle delta / query
  delta), clamped to 0-100. Nullopt with no disk to count. It is the mean, as in Task Manager's
  Processes header, not the busiest disk.
- `network_bytes_per_second` (`NetworkBytesPerSecond`): the in plus out octets over the elapsed time
  of the interfaces in both readings, matched by LUID, that are up, connected, a hardware interface
  and not a filter layer. `GetIfTable2` lists a hardware adapter once more per filter layer; these
  rules count it once and leave out virtual switch adapters and the loopback interface.

`cpu.interrupt_percent` is DPC and interrupt time over the processors' elapsed time as their own
counters measure it: nullopt when those did not advance between the two snapshots or the processor
count changed. It can be unknown while `cpu` is known.

`GetSystemTimes` and the processor counters can report idle above kernel or a time lower than the
previous read. `SystemCpuUsage` clamps idle to kernel, reads a time that moved back by at most one
default clock tick (15.625 ms) per processor as no change, and gives an unknown figure for a larger
move. `interrupt_percent` is unknown when its delta exceeds the processors' elapsed time.

Known limit: with more than 64 logical processors, the processor counters, the per-processor usage,
the interrupt percent and the Interrupts row cover the calling thread's processor group only
(unverified). The process list and per-process CPU cover every group.

## Testing

The tests are in `test/`; those that need this system's processes, sockets or modules run
unelevated.

| Tests | Guard |
|---|---|
| `ProcessArrangementTest`, `HeatmapTest`, `ProcessHighlightTest`, `HighlightPaletteTest`, `ColumnLayoutTest`, `NetworkLayoutTest`, `ProcessActivityTest` | `Arrange`, the categories, colors, scales and layouts, over values |
| `SnapshotterTest`, `HandleCacheTest`, `ToolhelpListTest`, `AccountNamesTest`, `GuiResourcesTest` | Through fakes: how often each column is read, the deltas, the parent links, and a reused PID never read through the old key |
| `ProcessSnapshotTest`, `ProcessStateTest` | On this system: both process lists against the documented calls and each other, and no process handle leaked |
| `SystemSnapshotTest`, `SystemTotalsTest`, `DiskActivePercentTest`, `NetworkBytesPerSecondTest`, `SystemTotalsLiveTest` | The system deltas and totals. A wait here is for the times to pass the previous snapshot by more than two ticks per processor, so that a later read inside the tolerance still advanced. The `logical_processors` count `FillDeltas` passes to `SystemCpuUsage` is not tested |
| `HandleSnapshotTest` | The handle table join, a table that grows, and a process created during the reads |
| `ModuleJoinTest`, `ModuleSnapshotTest`, `HeaderCacheTest`, `RowBytesTest`, `SystemViewsTest` | The module rows, over made-up lists and with the fixture DLLs of `test/support/modules`; a file on a share read only when asked, and a loader path that can lead to a server or a pipe never |
| `DotNetDetectorTest`, `FileImageExportsTest` | Each piece of .NET evidence, and an unreadable process as unknown |
| `EndpointDiffTest`, `EndpointJoinTest`, `EndpointAddressTest`, `EndpointSnapshotterTest`, `EndpointLifecycleTest` | The endpoint key, owners and address ranges, and this process's own sockets from open to `TIME_WAIT`; the IPv6 case skips where `::1` cannot be bound |
| `SnapshotAdminTest` (`admin`) | With `SeDebugPrivilege`: the class 5 list against Toolhelp32, the drivers' bases, a protected process's rows and System's views |
