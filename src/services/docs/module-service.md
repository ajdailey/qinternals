# ModuleService

`module_service.h` of [`services`](../README.md): the module searches of the window and of
`qi modules`.

`MakeModuleService` builds the service over the process list, loader walk and image flags the probe
report allows (`snapshot::ModuleSnapshotter`), System's views (`snapshot::ChooseSystemViews`: the
map-file rundown when elevated), the path map, the upper-case table and the program's
`enrich::Enricher`; it blocks, so a program calls it from a worker.

| Method | Pool | Busy | Delivers |
|---|---|---|---|
| `CheckPattern` | The caller's thread | - | As `HandleService::CheckPattern` |
| `Search` | I/O | Busy or continuous, as the guard passed | One result: the rows, their order (`SortModules`) when one is asked for, their index by process and base (`IndexByBase`), the processes read and those whose modules could not be read. With a check, before it: the files checked so far, when the count changed, at most every 100 ms |
| `Sort` | CPU | Busy | `SortModules` over the rows passed |
| `Discard`, `RunEvery` | CPU | Continuous | As `HandleService`'s |

A search takes one module snapshot of the query's processes (PID or name prefix) and keeps the rows
its filters (`ModuleFilter`) show:

- the pattern, a substring or a `query::Regex` compiled once, against either form of the path;
- without `mapped_views`, only images mapped executable: no data view and no image resource;
- with `relocated_only`, only `Relocation::kForced`. ASLR moves nearly every image, so its rows do not
  count as relocated; most kernel drivers do, since the system moves them whatever their file allows.

| `FoundModule` | Holds |
|---|---|
| `path` | The loader path, else the path map's display form of the NT path. For an image in the WOW64 loader list, the mapped file's drive or UNC path when it has one (`ShownPath`), since a 32-bit process's loader path can name the 64-bit file in `System32` |
| `mapped_file` | The mapped file's display form when `path` names another file ([Mapped file](#mapped-file)), else empty |
| `file` | The mapped file as a drive or UNC path, for Open File Location: from the NT path, else the loader path; empty without one |
| `facts` | The signature and version of the file, for a query with a `check`; null for a row without a file |
| `failure` | Why the process's modules could not be read, or why some are missing. Such a row stands for its process under `failed_processes`, while neither a pattern nor `relocated_only` filters the rows |

`ModuleSearchResult::system_views` states what the rows leave out of the files mapped into the
System process: that the views could not be read, with the error, that some may be missing, that
none has a name, or how many have none. It is empty where System is outside the query, has a failure
of its own, or the query lists no mapped view.

`share_headers` also reads the image headers of files on a share ([snapshot
README](../../snapshot/README.md#module-snapshot)). `qi modules` sets it. The GUI does not:
Auto-refresh and the lower pane query by themselves, and a server that does not answer would hold
I/O workers.

`check` reads the facts of each row's file through the
[`Enricher`](../../enrich/README.md#enricher), with one normal request per distinct file, files on a
share included. Paths are compared exactly, since a folder can tell names apart by case. The search
waits for every answer on its I/O worker and delivers the rows with their facts. Under
`unverified_only` it then leaves out the `kVerified` rows.

- The file checked is the one mapped at the row's base when the check runs, which must be the row's
  file, bound by a lock, a data file by its name alone (`CheckedFile::base`, `data`, [enrich
  README](../../enrich/README.md#the-file-of-a-request)), through the first row of each file, then
  each next row when that process exited or unmapped it, and the NT path alone only when every row's
  is gone. Another row takes that answer only while its own base maps the file
  (`GetMappedFileNameW`, one handle per process for the search), read with the file locked at its
  path (`enrich::Enricher::WhileLocked`; a mapped data file unlocked), or its process is gone; else
  it reads `kChanged`. On FAT and exFAT, where a file moved into the checked file's directory entry
  takes its identity, each other row is checked by itself instead. A main
  image row is checked by itself, so its image in memory is compared for its process; a driver's
  by its NT path, `\??\` as `\GLOBAL??\`. A row without an NT path is checked by the path its process
  reports in its loader list, which that process can write, only on a local drive and under `\\?\`
  (`enrich::FileTarget::stated`). A row of `snapshot::ModuleRow::main_image_unidentified` is checked
  as a module, and its signature's `image` reads `main image not identified`.
- Without `asked`, for a search that started by itself, the checks are lazy: they come after every other
  one, and a file on a share is not opened.
- A canceled search, or the shutdown, drops the checks that have not started and does not wait for
  one that runs. A check that ends unanswered as the shutdown begins cancels the search too.
- When a thread for a check or an answer cannot start, the search fails with that error.
- Each such search holds one of the I/O pool's 4 threads and needs another for its answers: 4 at once
  wait for each other until canceled.

## Mapped file

A process writes its own loader list, so the path in it can name another file than the one mapped, which
the facts are of. `MappedNames` compares the two for each row, the shown path first in display form
(`\SystemRoot` as the Windows folder):

- Paths equal but for case are one file.
- A mapped file on a share is not opened: the shown path in NT form (`PathMap::ToNt`, a mapped drive
  through its redirector) must name the same server, share and path, else it is another file. Another
  name of the same server counts as another file.
- Otherwise the identities of both files decide, each opened for its attributes, the shown path only
  where `native::OnLocalDrive` accepts it. A path whose file is gone or cannot be opened names another
  one, as after a rename of a loaded file.

`ModulePathText` writes the mapped file after the path.

Case alone tells no two files apart here, so a folder that does can hide the difference.

## Search handles

The snapshotter's process handles are closed after each search (`ReleaseHandles`), as
`HandleService`'s are.

A refused pattern fails with `ERROR_INVALID_PARAMETER`, a search canceled before its result is whole
with `ERROR_CANCELLED`.
