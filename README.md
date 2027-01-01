<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/icons/app/qinternals.svg">
  <img src="assets/icons/app/qinternals-light.svg" alt="QInternals logo" width="96" height="96">
</picture>

# QInternals

[![CI](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml)
[![Coverage](https://raw.githubusercontent.com/ajdailey/qinternals/badges/coverage.svg)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml?query=branch%3Amain)
[![CodeQL](https://github.com/ajdailey/qinternals/actions/workflows/codeql.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/security/code-scanning)
[![License](https://img.shields.io/github/license/ajdailey/qinternals)](LICENSE)

QInternals is a Windows application for inspecting processes, open handles, loaded modules and
network endpoints. It has a desktop program, `qinternals.exe`, and a command-line program,
`qi.exe`. QInternals needs no kernel driver, sends no telemetry and needs no account.

No release exists yet. The current build provides:

- The Processes tab: the process tree with live counters, and the handles or modules of the selected
  process.
- The Handles tab, and `qi handles`: a search of the open handles of every process.
- The Modules tab, and `qi modules`: a search of the loaded modules and mapped files of every
  process.
- The Network tab, and `qi network`: every TCP and UDP endpoint with its process.
- `qi capture`: a recording of the file, registry, process and network activity of every process,
  written to a CSV file or a capture file.
- File versions and [signature checks](docs/user-guide.md#signature-checks) in both programs.

The window has no activity capture yet, and file unlocking is not available yet.

Some features need administrator rights: recording with `qi capture`, reading other users'
processes, and the network and disk activity of each process. Address names, signature checks and
the [symbol server](docs/user-guide.md#symbol-server) use the network, and each can be turned off
([Network use](docs/user-guide.md#network-use)).

The [user guide](docs/user-guide.md) describes the window.

## Building

QInternals is written in C++23. Building needs Windows on x64, Visual Studio Build Tools 2026,
clang-format and clang-tidy 22.1.8, CMake 3.28 or later, Ninja and Git. From a developer prompt with
the Spectre-mitigated libraries:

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

`qi.exe` runs in Command Prompt or PowerShell and prints text or CSV:

| Command | Does |
|---|---|
| `qi handles` | Lists open handles by name, type or process |
| `qi modules` | Lists loaded modules and mapped files by path or process, with their signatures on request |
| `qi network` | Lists TCP and UDP endpoints with their processes |
| `qi capture` | Records activity to a CSV file or a capture file, and converts a capture file to CSV |
| `qi --version` | Prints the version, the Windows build and the settings folder |

[Command line](docs/command-line.md) covers the options, the output and the exit codes.

## Targets

QInternals targets Windows 10 22H2 and LTSC 2021, Windows 11 and Windows Server 2022, on x64 and
ARM64.

- CI runs the ARM64 tests on an ARM64 runner; the GUI and administrator lanes run on x64 only.
- On ARM64, use the ARM64 build: the x64 build run there logs no call stacks.
- Each program is one executable with the C++ runtime linked statically.
- Beside them ship Microsoft's `dbghelp.dll` and `msdia140.dll`, which read symbols. QInternals loads
  these two from its own folder only, and only the files it was built with, in a separate process of
  its own with restricted rights; without them it runs with symbols unavailable.

The first release is planned as a portable archive and an installer for each architecture:

| Target | Portable archive | Installer |
|---|---|---|
| windows-x86_64 | `qinternals-<version>-windows-x86_64-portable.zip` | `qinternals-<version>-windows-x86_64-setup.exe` |
| windows-aarch64 | `qinternals-<version>-windows-aarch64-portable.zip` | `qinternals-<version>-windows-aarch64-setup.exe` |

## Layout

| Path | Contents |
|---|---|
| `apps/` | Entry points, manifests and resources of `qinternals.exe` and `qi.exe` |
| `src/common/` | Error codes, result type, the `LogSink` interface, process identity, CSV fields, text without hidden characters and version |
| [`src/native/`](src/native/README.md) | Native-access library: owner types, scoped token state, undocumented-interface probes and layout tables |
| [`src/native_shell/`](src/native_shell/README.md) | The COM and shell calls of core code |
| [`src/workers/`](src/workers/README.md) | Thread pools, dedicated and terminable threads, the task wrapper, dispatchers and the ordered shutdown |
| [`src/log/`](src/log/README.md) | App log and debug log file |
| [`src/settings/`](src/settings/README.md) | Settings file and its location |
| [`src/startup/`](src/startup/README.md) | The start-up sequence both programs share |
| [`src/pe/`](src/pe/README.md) | PE header, export and version resource parsers, and the signs of a packed image |
| [`src/query/`](src/query/README.md) | The row filter and the linear-time regular expression engine searches use |
| [`src/paths/`](src/paths/README.md) | NT path translation, file identity and the paths on a share |
| [`src/etw/`](src/etw/README.md) | Real-time and system-logger ETW sessions, their consumer threads, the event payload reader, the Kernel-Network and Kernel-Disk decoders, the map-file rundown and the cleanup of stale sessions |
| [`src/snapshot/`](src/snapshot/README.md) | Process, system, handle, module and endpoint snapshots, with the process handle cache |
| [`src/names/`](src/names/README.md) | Handle names, the type table and the reasons for names that cannot be read |
| [`src/enrich/`](src/enrich/README.md) | Signature verdicts and version facts of files, host names of addresses, and the symbol engine over the shipped `dbghelp.dll` |
| [`src/history/`](src/history/README.md) | Counter rings and the ambient refresh |
| [`src/capture/`](src/capture/README.md) | The activity capture's sessions, the open files and keys at the start, the event decoders, the bounded queues with their loss accounting, the merge, the store, the CSV export and the capture file format |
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
| [`docs/user-guide.md`](docs/user-guide.md) | The window: tabs, network use, signature checks, the symbol server and the settings folder |
| [`docs/command-line.md`](docs/command-line.md) | `qi.exe`: commands, options, output, capture files and exit codes |
| [`docs/building.md`](docs/building.md) | Requirements, presets, test lanes and the gate |
| [`docs/ci.md`](docs/ci.md) | CI jobs, runners, coverage and reruns |
| [`SECURITY.md`](SECURITY.md) | How to report a vulnerability privately, and the supported versions |
| [`LICENSE`](LICENSE) | The Apache License 2.0 |
| [`NOTICE`](NOTICE) | Copyright and licenses of third-party components |
