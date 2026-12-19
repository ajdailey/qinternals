<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/icons/app/qinternals.svg">
  <img src="assets/icons/app/qinternals-light.svg" alt="QInternals logo" width="96" height="96">
</picture>

# QInternals

[![CI](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml)
[![Coverage](https://raw.githubusercontent.com/ajdailey/qinternals/badges/coverage.svg)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml?query=branch%3Amain)
[![CodeQL](https://github.com/ajdailey/qinternals/actions/workflows/codeql.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/security/code-scanning)
[![License](https://img.shields.io/github/license/ajdailey/qinternals)](LICENSE)

QInternals is a native Windows application for system inspection: live process
activity capture (file, registry, process, thread, image and network events),
open handles and loaded modules, through a desktop program, `qinternals.exe`,
and a command-line program, `qi.exe`. Both present the same core. QInternals
needs no kernel driver, has no telemetry and needs no account.

QInternals is written in C++23. No release exists yet. The Processes tab
works: the process tree with a filter, highlights, columns and live counters,
and a lower pane with the selected process's handles or modules. The Handles
tab searches the open handles of every process by name and type, and the
Modules tab the loaded modules and mapped files of every process by path;
`qi.exe` (`qi handles`, `qi modules`) searches both also by process, and
`qi network` lists every TCP and UDP endpoint. The Network tab lists them too,
refreshed while it shows, with new, changed and closed rows marked and, run as
administrator, each connection's bytes and rates. With Options > Resolve Addresses,
on at first, the tab sends a DNS reverse lookup for each remote address on screen
that the resolver has not cached. Both programs show the version and check the
signature of a file ([Signature checks](#signature-checks)).
Capture and file unlocking are not built yet.

## Signature checks

QInternals checks no signature until asked:

| Where | What is checked |
|---|---|
| Options > Verify Signatures (off at first) | The files of the rows on screen, in the background: the Verified Signer column of the Processes tab, which turning the option on shows, and the Verified column the lower pane then has |
| Verify on the Modules tab, then Search | Every file the search finds. Not verified only leaves out the files whose verdict is `verified`, also with `(image not compared: ...)`; untrusted and unknown ones stay |
| Verify Signature in the menu of a process or a module | That file |
| `qi modules -s` or `-u` | Every file the search finds ([below](#command-line)) |

By default Windows then contacts the servers named in the certificates, for revocation data and for an
issuer certificate that a signature lacks. Options > Check Revocation Online, on at first, turns that
off for every check in the window, and `-c` for `qi modules`; a file whose status is not in Windows'
cache then shows "verified, revocation not checked online". An Auto-refresh of the Modules tab asks no
server.

The Description, Company and Version columns and the "May be packed" highlight read the file alone. A
file on a network share is read only for a search with Verify, Verify Signature and `qi modules`. An
Auto-refresh of a search with Verify reads none: such a row then shows `(not checked: on a share)`,
unless Verify Signature gave it a verdict, which stays while the same file is mapped there.

## Building

Building needs Windows on x64, Visual Studio Build Tools 2026, clang-format and clang-tidy 22.1.8,
CMake 3.28 or later, Ninja and Git. From a developer prompt with the Spectre-mitigated libraries:

```powershell
scripts\fetch-symbol-dlls.ps1
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release
```

`scripts\gate.ps1` runs every check: formatting, static analysis, builds, tests, sanitizers and
fuzzing. [Building QInternals](docs/building.md) covers the requirements, presets, test lanes and
gate steps; [Continuous integration](docs/ci.md) covers what runs on hosted runners.

## Command line

```
qi [-d error|warn|info|debug|trace] [-l] --version
qi [-d ...] [-l] handles [-p <pid or name>] [-t <type>] [-r] [-a] [-n] [-v] [[--] <pattern>]
qi [-d ...] [-l] modules [-p <pid or name>] [-r] [-n] [-v] [-s] [-u] [-c] [[--] <pattern>]
qi [-d ...] [-l] network [-p <pid or name>] [-n] [-v]
```

`qi handles` lists the handles whose name contains `<pattern>`, compared without case, or every
named handle without one. File names show drive letters and registry keys `HKLM`, `HKCU`, `HKCR` or
`HKU`; the pattern matches either that form or the NT form.

| Option | Effect |
|---|---|
| `-p <pid or name>` | One process: a PID, or a prefix of the process name, as `handle.exe -p` |
| `-t <type>` | One object type, such as `File`, `Key` or `Section` |
| `-r` | `<pattern>` is a regular expression (linear time, at most 1,024 characters; no back-references or look-around) |
| `--` | The next argument is the pattern, also when it starts with `-` |
| `-a` | Also the handles without a name, with the reason where the name could not be read, as `handle.exe -a` lists every type |
| `-n` | NT paths (`\Device\HarddiskVolume3\...`) instead of drive letters |
| `-v` | CSV with a header line, as `handle.exe -v` |

Each row is the process, PID, type, handle value and name. A handle whose name cannot be read shows
the reason: pending synchronous I/O, a protected process, access denied, a process that exited or a
handle closed since the snapshot. Run elevated to read other users' processes. The exit code is 0
when the search ends, 1 when it fails or Ctrl+C stops it, and 2 for a refused command line or
pattern.

`qi modules` lists each process's images and mapped data views whose path contains `<pattern>`, with
`-p`, `-r`, `--`, `-n` and `-v` as for `qi handles`. A text row is the process, PID, base, size,
kind and path, with "(mapped file: ...)" after a path that names another file than the mapped one; a
32-bit image of a 32-bit process shows the file that is mapped, such as `SysWOW64\ntdll.dll`, where
the loader names `System32`. The kinds are `image`, `mapped` (a data view) and `resource` (an image
mapped with `LOAD_LIBRARY_AS_IMAGE_RESOURCE`). The CSV adds the architecture, the relocation
(`none`, `ASLR`, or `forced` for an image moved although it is not dynamic-base), the preferred
base, the loader lists that hold the image (`native`, `WOW64` or both), the load count (4294967295
for a module the loader never unloads) and the load reason. A protected process lists its images and
views with "(unavailable: protected process)" for the load count and reason. The System process
lists the kernel drivers when run elevated; without administrator rights the system withholds every
driver address (measured on 26300) and System is reported on stderr instead. A process whose memory
cannot be read is reported on stderr and the search goes on.

Three options add the signature and the version of each row's file:

| Option | Effect |
|---|---|
| `-s` | After each row, its file's verdict, signer, company, description and file version, separated by `\|`; with `-v`, six more CSV columns, the last being the mapped file where the row's path names another one. A version that could not be read prints as empty columns, like a file without one. The rows print once every file is checked |
| `-u` | As `-s`, with only the rows that are not plain `verified`: a file whose revocation status is unknown and a row without a file stay in, a `verified` one with `(image not compared: ...)` does not |
| `-c` | With `-s` or `-u`: revocation data from Windows' cache only; no certificate server is asked. Alone it has no effect |

```
qi modules -u -c -p explorer
```

A signature check is online by default. Windows then asks the servers named in the certificates for
revocation data, and downloads an issuer certificate that a signature lacks; `-c` stops both. A
server that does not answer can hold one check for 40 s or more; four run at once, and Ctrl+C ends
the run meanwhile. Files on a network share are checked too.

| Verdict | Meaning |
|---|---|
| `verified` | A trusted signature in the file or in a Windows catalog, with no certificate revoked |
| `verified, revocation not checked online` | The same under `-c`, with no revocation data in the cache |
| `verified, revocation unknown: ...` | The same online: the servers gave no answer |
| `unsigned` | No signature in the file or in a catalog |
| `damaged signature` | The file, or a catalog that lists it, has a signature that cannot be read whole |
| `not trusted: ...` | The reason, such as a file changed after it was signed, with Windows' code, or with `chain` and the error bits of the certificate chain where those are the reason |
| `revoked` | A certificate of the signature was revoked |
| `(could not be read: ...)` | The error |
| `(changed during the check)` | The file's content, name, links or attributes changed meanwhile |
| `image in memory differs from its file (...)` | A process's main image runs code its file does not hold |
| `(not checked: on a share)` | A check nobody asked for left a file on a network share alone, or the process gives a path that is not on a local drive |
| `(no file)` | The row has no path |

The verdict is for the file on disk now, which can differ from what a process loaded from that path.
It is for the mapped file, which a row names when the path the process reports is another file's: the
file was renamed since, or the process changed its own list. For a row whose mapped file Windows does
not name, it is for the file the process reports, read only on a local drive: a process can write a
path that leads to a server or a pipe. Two paths are told apart by opening both files for their
identity; a file on a network share is not opened for that, and two such paths must name the same
server, share and path.

In the window and in `qi modules -s`, a process's verdict is for the file it runs and a module's for
the file mapped at its base when the check runs. The check opens the file at the path Windows gives
for the process's image or for the base, locks that path against rename for a moment, and then
requires the locked file to be the opened one and Windows to give the same path. A program that
renames or swaps its file gets its own file's verdict or `(changed during the check)`; so does a
module whose base maps another file than its row's. Not covered: files on a network share, and
mapped data files, whose name alone is compared.

The verdict is of the file's content when the check runs, which a process can have changed after it
started (Process Herpaderping, Doppelganging). The window, and `qi modules -s` for a process's main
image, compare the image in memory with its file: its headers and its read-only code, in every
mapping of the file. A difference reads `image in memory differs from its file (...)`, and so does a
part of a mapping, still mapped, that cannot be read once the process is open. A process QInternals cannot open
for reading keeps its verdict with `(image not compared: ...)`, and so does a secure (IUM) process,
whose memory no other process can read, and one that exits during the check. A live process that
maps no image of its file reads `differs (no mapping of the file)`. A process that renames its file during `qi modules -s`, or
whose file name cannot be read before or after the listing, reads `(image not compared: main
image not identified)`. Not compared: read-only data, writable
code, the `fothk` section Windows writes into as it maps a program, code outside the file's mappings,
loaded modules, and changes made after the check
([enrich README](src/enrich/README.md#image-in-memory)). An AnyCPU .NET Framework program can read
`differs`: the loader rewrites its headers. So can a program run under a debugger, which writes its
breakpoints into the code.
The signer's name of a file that is not verified proves nothing.

`qi network` lists every TCP and UDP endpoint, IPv4 and IPv6, with its process.

| Option | Effect |
|---|---|
| `-p <pid or name>` | One process, as for `qi handles` |
| `-n` | Numeric addresses and ports: no name lookup |
| `-v` | CSV with a header line |

A text row is the process, PID, protocol (`TCP`, `TCP6`, `UDP`, `UDP6`), local and remote end,
state and service; an IPv6 address shows in brackets, and every port prints. The CSV gives each
port a column of its own, in decimal, and adds the socket's creation time in UTC. The process column
reads `(no process)` for PID 0, which a connection in `TIME_WAIT` has, and `(exited)` for a socket
whose process has ended. The service is the owner module Windows names for the socket: for a
service in a shared `svchost.exe`, the service name; for another process, its file name. Run elevated to read other users' processes.

Without `-n`, each remote address resolves to a host name, which sends a DNS reverse lookup for an
address the resolver has not cached; unspecified and loopback addresses are never looked up. Ports
take their names from the local services file, which sends nothing. The rows print once every
lookup has answered, or 5 s after the lookups start, however many addresses there are; an address
without an answer by then prints as numbers, including one still queued behind the 4 lookups that
run at once. The local address always prints as numbers. `qi network` reads the endpoint tables once
and counts no bytes.

The exit code is 0 when every table is read, 1 when a table cannot be read (reported on stderr after
the rows), the list fails or Ctrl+C stops it, and 2 for a refused command line.

A CSV field that starts with `=`, `+`, `-`, `@`, a tab or a carriage return is written with a
leading `'`, so a spreadsheet does not run it as a formula.

## Symbol server

Options > Symbols sets the symbol server QInternals downloads PDB files from, and the cache folder
they are kept in. No server is set by default, and then no symbol request leaves the computer.
Microsoft's Server fills in `https://msdl.microsoft.com/download/symbols`. In this version only the
dialog's Test sends a request: it fetches the PDB of this system's `ntdll.dll` and names one
address in it.

- The URL must be `https://`, without a user name, password, query or fragment.
- Requests go through the proxy Windows is set to use. No credentials are sent; a server that asks
  for them fails the request. A redirect is followed to an `https://` address only, at most 5 times.
- A request names the PDB file and its key (GUID and age) in the URL, with the user agent
  `QInternals/<version>`; nothing in it names the user or the computer.
- A download is kept only when it is the PDB asked for, and Cancel ends it at once.
- The cache folder, `Symbols` in the settings folder by default, is created readable by the user
  alone. An existing folder is used only when no other account owns it or can write in it, and a
  chosen one only when no other account can rename a folder above it; the dialog says why it
  refuses one. Clear Cache deletes the PDB files in it.
- Save Diagnostics records whether a server is set, never its address, and no log line names it.
- `_NT_SYMBOL_PATH`, `_NT_SYMBOL_PROXY` and the `SYMSRV_*` variables are not read.

## Targets

QInternals targets Windows 10 22H2 and LTSC 2021, Windows 11 and Windows Server 2022, on x64 and
ARM64. CI runs the ARM64 tests on an ARM64 runner; the GUI and administrator lanes run on x64 only.
The x64 build run emulated on ARM64 reports stack capture unavailable in its log; use the ARM64
build there. Each program is one executable with the C++ runtime linked statically. Beside them ship
Microsoft's `dbghelp.dll` and `msdia140.dll`, which read symbols. QInternals loads
these two from its own folder only, and only the files it was built with; without them it runs
with symbols unavailable. The first release is planned as a portable archive and an installer for
each architecture:

| Target | Portable archive | Installer |
|---|---|---|
| windows-x86_64 | `qinternals-<version>-windows-x86_64-portable.zip` | `qinternals-<version>-windows-x86_64-setup.exe` |
| windows-aarch64 | `qinternals-<version>-windows-aarch64-portable.zip` | `qinternals-<version>-windows-aarch64-setup.exe` |

## Layout

| Path | Contents |
|---|---|
| `apps/` | Entry points, manifests and resources of `qinternals.exe` and `qi.exe` |
| `src/common/` | Error codes, result type, the `LogSink` interface, process identity and version |
| [`src/native/`](src/native/README.md) | Native-access library: owner types, scoped token state, undocumented-interface probes and layout tables |
| [`src/workers/`](src/workers/README.md) | Thread pools, dedicated and terminable threads, the task wrapper, dispatchers and the ordered shutdown |
| [`src/log/`](src/log/README.md) | App log and debug log file |
| [`src/settings/`](src/settings/README.md) | Settings file and its location |
| [`src/startup/`](src/startup/README.md) | The start-up sequence both programs share |
| [`src/pe/`](src/pe/README.md) | PE header, export and version resource parsers, and the signs of a packed image |
| [`src/query/`](src/query/README.md) | The linear-time regular expression engine searches use |
| [`src/paths/`](src/paths/README.md) | NT path translation, file identity and the paths on a share |
| [`src/etw/`](src/etw/README.md) | Real-time ETW sessions, their consumer threads, the event payload reader, the Kernel-Network decoder and the cleanup of stale sessions |
| [`src/snapshot/`](src/snapshot/README.md) | Process, system, handle, module and endpoint snapshots, with the process handle cache |
| [`src/names/`](src/names/README.md) | Handle names, the type table and the reasons for names that cannot be read |
| [`src/enrich/`](src/enrich/README.md) | Signature verdicts and version facts of files, host names of addresses, and the symbol engine over the shipped `dbghelp.dll` |
| [`src/history/`](src/history/README.md) | Counter rings and the ambient refresh |
| [`src/services/`](src/services/README.md) | Asynchronous adapters from controllers to components, with the busy guard and its coverage table |
| [`src/controllers/`](src/controllers/README.md) | Controllers with their generations, enablement tables and busy counts |
| [`src/cli/`](src/cli/README.md) | The console presentation of `qi.exe` |
| [`src/ui/`](src/ui/README.md) | The Win32 views of `qinternals.exe`: main window, Processes, Handles, Modules and Network tabs, theme, icons, dispatcher, modal dialogs |
| [`src/ui_native/`](src/ui_native/README.md) | The undocumented UI interfaces that dark mode and the row descriptions use |
| `src/ui_thread_bans/` | A header force-included into UI and controller sources, where the blocking Win32 calls it lists fail to compile |
| `cmake/` | Target helpers, the MVC dependency check, and compiler and linker flags |
| `scripts/` | The gate and its checks, formatting and icon rendering |
| `.semgrep/` | Semgrep rules, each with its test file |
| `fuzz/` | libFuzzer targets, one directory each |
| `test/support/` | Shared test helpers |
| `test/planted/` | Planted violations, one per check, built and scanned only by the gate |
| `test/fixtures/` | Byte-exact test inputs |
| `assets/icons/` | Application, UI and handle type icons: SVG sources and rendered `.ico` files |
| `third_party/` | WIL and GoogleTest at pinned releases (`VERSIONS.txt`); the pins and license terms of the symbol DLLs (`symbol_dlls/`) |

## Documents

| Document | Covers |
|---|---|
| [`docs/building.md`](docs/building.md) | Requirements, presets, test lanes and the gate |
| [`docs/ci.md`](docs/ci.md) | CI jobs, runners, coverage and reruns |
| [`LICENSE`](LICENSE) | The Apache License 2.0 |
| [`NOTICE`](NOTICE) | Copyright and licenses of third-party components |
