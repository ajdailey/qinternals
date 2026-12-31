# ModuleService

`module_service.h` of [`services`](../README.md): the module searches of the window and of
`qi modules`.

`MakeModuleService` builds the service over the sources the probe report allows, System's views (the
map-file rundown when elevated) and the program's `enrich::Enricher`; it blocks, so a program calls
it from a worker.

`Search` delivers one result, already sorted when an order is asked for; with a check, the files
checked so far before it. A refused pattern fails with `ERROR_INVALID_PARAMETER`, a search canceled
before its result is whole with `ERROR_CANCELLED`.

A search takes one module snapshot of the query's processes (PID or name prefix) and keeps the rows
its filters (`ModuleFilter`) show:

- the pattern, against either form of the path;
- without `mapped_views`, only images mapped executable: no data view and no image resource;
- with `relocated_only`, only `Relocation::kForced`. ASLR moves nearly every image, so its rows do
  not count as relocated; most kernel drivers do.

| `FoundModule` | Holds |
|---|---|
| `path` | The loader path, else the path map's display form of the NT path. For an image in the WOW64 loader list, the mapped file's path when it has one, since a 32-bit process's loader path can name the 64-bit file in `System32` |
| `mapped_file` | The mapped file's display form when `path` names another file ([Mapped file](#mapped-file)), else empty |
| `file` | The mapped file as a drive or UNC path, for Open File Location; empty without one |
| `failure` | Why the process's modules could not be read, or why some are missing. Such a row stands for its process under `failed_processes`, while neither a pattern nor `relocated_only` filters the rows |

`ModuleSearchResult::system_views` states what the rows leave out of the files mapped into the
System process, for a query that lists mapped views.

`share_headers` also reads the image headers of files on a share ([snapshot
README](../../snapshot/README.md#module-snapshot)). `qi modules` sets it. The GUI does not:
Auto-refresh and the lower pane query by themselves, and a server that does not answer would hold
I/O workers.

`check` reads the facts of each row's file through the
[`Enricher`](../../enrich/README.md#enricher), one request per distinct file, files on a share
included. The search waits for every answer on its I/O worker and delivers the rows with their
facts. Under `unverified_only` it then leaves out the `kVerified` rows.

- The file checked is the one mapped at the row's base when the check runs, which must be the row's
  file, bound by a lock, a data file by its name alone (`CheckedFile::base`, `data`, [enrich
  README](../../enrich/README.md#the-file-of-a-request)). The check goes through the first row of
  each file, then each next row when that process exited or unmapped it, and the NT path alone only
  when every row's is gone.
- Another row takes that answer only while its own base maps the file, read with the file locked at
  its path (`enrich::Enricher::WhileLocked`; a mapped data file unlocked), or its process is gone;
  else it reads `kChanged`. On FAT and exFAT, where another file can take the checked file's
  identity, each other row is checked by itself instead.
- These rows are checked in their own way:

  | Row | Check |
  |---|---|
  | A main image | By itself, so its image in memory is compared for its process |
  | A driver | By its NT path, `\??\` as `\GLOBAL??\` |
  | Without an NT path | By the path its process reports in its loader list, which that process can write, only on a local drive and under `\\?\` (`enrich::FileTarget::stated`) |
  | `snapshot::ModuleRow::main_image_unidentified` | As a module; its signature's `image` reads `main image not identified` |
- Without `asked`, for a search that started by itself, the checks are lazy, and a file on a share
  is not opened.
- A cancel, or the shutdown, does not wait for a check that runs.
- Each such search holds one of the I/O pool's 4 threads and needs another for its answers: 4 at
  once wait for each other until canceled.

## Mapped file

A process writes its own loader list, so the path in it can name another file than the one mapped,
which the facts are of. `MappedNames` compares the two for each row. Paths equal but for case are
one file; otherwise the identities of both files decide, each opened for its attributes.

- The shown path is opened only where `native::OnLocalDrive` accepts it; a path whose file is gone
  or cannot be opened names another file.
- A mapped file on a share is not opened: the shown path must name the same server, share and path,
  else it is another file, also for another name of the same server.

`ModulePathText` writes the mapped file after the path.

Case alone tells no two files apart here, so a folder that does can hide the difference.
