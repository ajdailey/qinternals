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

Without the class 5 layout of `SystemProcessInformation` the process list is `ToolhelpProcessList`,
which the probe report and the log state. Without the processor counters the process snapshot has no
Interrupts row and the system snapshot no per-processor or interrupt figures.

### Toolhelp32 list

`ToolhelpProcessList` takes PID, parent PID, image name and thread count from
`CreateToolhelp32Snapshot` and the rest through a handle per process. Compared with the class 5
list:

- A process that cannot be opened has create time 0 and no counters. A second one that takes its PID
  between two snapshots reads as the same process.
- Private working set, virtual size, session and base priority are always nullopt.
- `Take` reads a second listing when it opened a process anew, since the PID can have been reused
  after the first one. Keep the new handles open across that read: an open handle keeps its PID from
  reuse.

## Process snapshot

`ProcessSnapshotter::Take(columns, stop)` returns rows sorted by `ProcessKey` (PID and create time).
Every field but the requested columns comes from the process list. The class 5 list opens no
process, so protected processes get their counters too.

- Idle (PID 0) and Interrupts (`kInterruptsPid`) are pseudo rows with an empty name, which the
  presentation supplies.
- `parent` names a process created no later than the row, since the PID of an exited creator can be
  reused. A row with create time 0 links to no parent and is none.
- `cpu_percent` is of all logical processors, `io_bytes_per_second` of read, write and other bytes.
  Both are nullopt, never 0, when they are not known: for a key or a counter the previous snapshot
  lacks, and `cpu_percent` for two snapshots inside one clock tick (15.6 ms by default).

`Take` runs one call at a time. `ResolveAccounts` and `RunAccountLookups` may run beside it.
`ReleaseHandles` must run after the last `Take`, which would reopen what it closes: the ambient task
calls it in shutdown step 5, after the step-3 join.

## Columns and the handle cache

A `Column` needs a query the process list does not answer. It runs only while the column is
requested. A failed open or query is the column's error; the row stays.

| Column | Read |
|---|---|
| `kUser` | SID once per key; its account name [apart](#account-names) |
| `kImagePath` | Once per key: a rename of the running file does not show. A file check reads the path again ([enrich README](../enrich/README.md#the-file-of-a-request)) |
| `kPackage`, `kProtection` | Once per key |
| `kGuiObjects` | Each snapshot. A process of another session gives `kErrorOtherSession` |
| `kJob` | Each snapshot: a process can join a job later |
| `kServices` | One read of the service control manager for every row, each snapshot. Windows leaves out, with no error, a service this process may not query, so a run without administrator rights can show a process that hosts only such services as hosting none |

A row's `suspended` comes with the class 5 list and is nullopt from the Toolhelp32 list.
`open_error` is the row's failed open, apart from a query's error.

`ProcessHandleCache` keeps one handle per key, opened with `PROCESS_QUERY_LIMITED_INFORMATION`
(`PROCESS_VM_READ` only for a caller that asks), until the key leaves the snapshot. Each open is
checked against the key's create time, so a reused PID fails and is never read as the old process. A
failed open is kept per key and access and not tried again.

### Account names

`Take` never looks up an account name: `LookupAccountSidW` can wait on a domain controller and
cannot be canceled. `AccountNames` queues an unknown SID; the `qi-sid` thread
(`Workers::DedicatedAbandonable`, started by `history`'s `AmbientRefresh`) looks it up, and the next
snapshot carries the name or the error. A lookup blocked at shutdown is left to end with the process
([workers README](../workers/README.md#abandonable-threads)). The handle search waits for token
names through `WaitFor`.

The lookup covers every process's user, also with the User column hidden; on a domain member Windows
can send it to a domain controller (Documented).

## Handle snapshot

`HandleSnapshotter::Take` reads the handle table, then the process list, whose create times give
each `HandleRow` its holder's `ProcessKey`. The rows of a process that exited or started between the
two reads are not `listed`: do not take them for the process that has the PID now. A table over 256
MiB fails `Take`. `Take` may run on several threads at once. Names are read by `src/names`.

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
younger than `ModuleScope::views_reuse` (at most 60 s). `ModuleProcess::views` tells how the read
went, and `ModuleProcess::unnamed_views` counts the views left out for want of a name; the Modules
tab's status and `qi modules` show both ([services](../services/docs/module-service.md)):

| `views` | When |
|---|---|
| `kFailed` | The rundown failed, or this process is not elevated (`UnavailableSystemViews`): the drivers alone, with the error in `views_failure` |
| `kIncomplete` | The rundown was incomplete; its rows stay |
| `kNoneNamed` | A complete rundown named none of System's views, or has none |

## Endpoint snapshot

`EndpointSnapshotter::Take(stop)` reads the four tables through `EndpointSource`
(`SystemEndpointSource`: [native](../native/README.md#endpoint-tables)). A table that fails is
recorded in `EndpointSnapshot::failures` and its rows are absent. `Take` may run on several threads
at once, and fails only when `stop` is requested.

- Owner: the newest process of the row's PID created at or before the socket. None is
  `owner_exited`. A failed process list leaves every owner empty and sets `owners_failure`.
- A `TIME_WAIT` row reads PID 0. It takes the owner of the connection it follows in the snapshot
  before while that process runs, so a PID or process filter keeps it. Call `ForgetConnections` when
  a watch starts and stops.
- Service: the owner module's name, looked up once for a socket. A failed lookup, such as another
  account's process without administrator rights, leaves it empty.

`endpoint_snapshot.h` also decides by range which addresses are looked up. `IsLookedUp` refuses
every unspecified and loopback address, and `IsOwnNetwork` tells whether a name lookup can ask the
address itself. `IsLoopback` keeps loopback traffic out of a process's Network rate.

### Diff key

`KeyOf` and `SameSocket` decide which rows of two snapshots are one endpoint; every comparison must
go through them. The key has the PID for a listener and a UDP socket only, since a connection's
`TIME_WAIT` row reads PID 0. A TCP state change is a changed row, and a UDP row is never changed.
Several sockets can share a key, and two UDP sockets created under 1 ms apart an `EndpointId` too.

`Diff(prev, next)` gives the added, closed and changed rows. A row of a table that failed in either
snapshot is in no list, so a table that stops reading shows no closed rows.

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

`ColumnLayout` is the shown columns, left to right, with widths at 96 DPI; the Process column is
always shown. New columns append to `ProcessColumn`, whose order is the Columns dialog's; the
default columns are a list of their own. `Requested` gives the snapshot columns the shown ones read,
so a hidden column costs no query. `ColumnSets` are named layouts, at most 20, whose names hold at
most 60 characters and compare without case. `NetworkLayout` is the Network tab's layout of
`NetworkColumn`s.

`Files` and `FileNeedsOf` name the columns that show a process's file: Description, Company and Version
its version resource, Verified Signer its signature. No snapshot reads them: what
[`enrich`](../enrich/README.md) found comes as a `FileFactsMap`, by process (`FileRowKey`).

`Classify` gives a row one `HighlightCategory`: the first of exiting, new, suspended, protected,
packed, packaged, job, service, .NET and own that holds and is switched on in the
`HighlightPalette`. A value not read, or whose query failed, does not put the row in its category.

What no snapshot reads comes with the `ArrangeRequest`: whether a process runs .NET
(`DotNetResults`), the sign of a packer (`enrich::PackedSign`, in the `FileFactsMap`), the physical
memory Memory % divides by, and the counters sessions' rates for Network and Disk
(`ProcessActivity`, by PID; 0 for a process younger than the rate, which belongs to an earlier one
with the PID).

The palette's default colors are one table (`kDefaults`, `highlight.cpp`). A default color must give
its theme's text, dimmed text included, a contrast of at least 4.5 (`kTextContrast`).

A heatmap cell of CPU is shaded up to every processor busy, one of a memory column up to physical
memory, and one of I/O, Network or Disk up to the largest rate among the rows shown. Idle's CPU and
an uncounted rate are not shaded.

## Arranged rows

`Arrange` turns a snapshot into the rows the Processes tab shows (`ArrangedRows`). It is a pure
function over values and runs on a worker (`services::ProcessService::Arrange`).

- The tree has the matches of the filter and their ancestors, an ancestor that does not match dimmed
  and not counted; the flat list has the matches alone. In the flat list a row without a value comes
  last in both directions, and equal values are in `ProcessKey` order.
- Against the snapshot shown before, a process it lacks is new, and one that has left since keeps
  its row and place, exiting. An exiting row is not counted.
- A sort by a column of the files reads `ArrangeRequest::sort_files`, which the caller can keep
  older than the facts it shows, so that no answer alone moves a row. By Verified Signer, files
  without a trusted signature come before the signers.
- The filter is a case-insensitive substring of the shown name, the decimal PID, the shown user and
  the image path.
- The walk of parents must not recurse: a chain can have any length, and parent links can form a
  cycle.

## System snapshot

`SystemSnapshotter::Take` reads the system times, the processor counters, memory, I/O, the disks and
the network interfaces; each field is a `Result`. `cpu`, `processor_usage`, `io_rates`,
`disk_active_percent` and `network_bytes_per_second` are deltas against the previous snapshot,
nullopt on the first.

- `disk_active_percent` is the mean over the disks, as in Task Manager's Processes header, not the
  busiest disk.
- `network_bytes_per_second` counts the hardware interfaces that are up and connected. `GetIfTable2`
  lists a hardware adapter once more per filter layer: count only rows that are no filter layer.
- `GetSystemTimes` and the processor counters can report idle above kernel, or a time lower than the
  previous read. `SystemCpuUsage` accepts a move back of one clock tick per processor and gives an
  unknown figure for a larger one. `interrupt_percent` can be unknown while `cpu` is known.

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
