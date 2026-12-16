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
`qi.exe` (`qi handles`, `qi modules`) searches both also by process. Capture,
the network list and file unlocking are not built yet.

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
qi [-d ...] [-l] modules [-p <pid or name>] [-r] [-n] [-v] [[--] <pattern>]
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
kind and path; a 32-bit image of a 32-bit process shows the file that is mapped, such as
`SysWOW64\ntdll.dll`, where the loader names `System32`. The kinds are `image`, `mapped` (a data
view) and `resource` (an image mapped with `LOAD_LIBRARY_AS_IMAGE_RESOURCE`). The CSV adds the
architecture, the relocation (`none`, `ASLR`, or `forced` for an image moved although it is not
dynamic-base), the preferred base, the loader lists that hold the image (`native`, `WOW64` or both),
the load count (4294967295 for a module the loader never unloads) and the load reason. A protected
process lists its images and views with "(unavailable: protected process)" for the load count and
reason. The System process lists the kernel drivers when run elevated; without administrator rights
the system withholds every driver address (measured on 26300) and System is reported on stderr
instead. A process whose memory cannot be read is reported on stderr and the search goes on.

A CSV field that starts with `=`, `+`, `-`, `@`, a tab or a carriage return is written with a
leading `'`, so a spreadsheet does not run it as a formula.

## Targets

QInternals targets Windows 10 22H2 and LTSC 2021, Windows 11 and Windows Server 2022, on x64 and
ARM64. CI runs the ARM64 tests on an ARM64 runner; the GUI and administrator lanes run on x64 only.
The x64 build run emulated on ARM64 reports stack capture unavailable in its log; use the ARM64
build there. Each program is one executable with the C++ runtime linked statically. Beside them ship
Microsoft's `dbghelp.dll`, `symsrv.dll` and `msdia140.dll`, which read symbols. QInternals loads
these three from its own folder only, and only the files it was built with; without them it runs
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
| [`src/pe/`](src/pe/README.md) | PE header, export and version resource parsers |
| [`src/query/`](src/query/README.md) | The linear-time regular expression engine searches use |
| [`src/paths/`](src/paths/README.md) | NT path translation and file identity |
| [`src/snapshot/`](src/snapshot/README.md) | Process, system, handle and module snapshots, with the process handle cache |
| [`src/names/`](src/names/README.md) | Handle names, the type table and the reasons for names that cannot be read |
| [`src/enrich/`](src/enrich/README.md) | The symbol engine over the shipped `dbghelp.dll` |
| [`src/history/`](src/history/README.md) | Counter rings and the ambient refresh |
| [`src/services/`](src/services/README.md) | Asynchronous adapters from controllers to components, with the busy guard and its coverage table |
| [`src/controllers/`](src/controllers/README.md) | Controllers with their generations, enablement tables and busy counts |
| [`src/cli/`](src/cli/README.md) | The console presentation of `qi.exe` |
| [`src/ui/`](src/ui/README.md) | The Win32 views of `qinternals.exe`: main window, Processes, Handles and Modules tabs, theme, icons, dispatcher, modal dialogs |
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
