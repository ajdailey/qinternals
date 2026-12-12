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
works: the process tree with a filter, highlights, columns and live counters.
Capture, handles, modules, the network list and file unlocking are not built
yet, and `qi.exe` prints its version only.

## Building

Building needs Windows on x64, Visual Studio Build Tools 2026, clang-format and clang-tidy 22.1.8,
CMake 3.28 or later, Ninja and Git. From a developer prompt with the Spectre-mitigated libraries:

```powershell
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release
```

`scripts\gate.ps1` runs every check: formatting, static analysis, builds, tests, sanitizers and
fuzzing. [Building QInternals](docs/building.md) covers the requirements, presets, test lanes and
gate steps; [Continuous integration](docs/ci.md) covers what runs on hosted runners.

## Targets

QInternals targets Windows 10 22H2 and LTSC 2021, Windows 11 and Windows Server 2022, on x64 and
ARM64. CI runs the ARM64 tests on an ARM64 runner; the GUI and administrator lanes run on x64 only.
The x64 build run emulated on ARM64 reports stack capture unavailable in its log; use the ARM64
build there.
Each program is one executable with the C++ runtime linked statically. The first release is planned
as a portable archive and an installer for each architecture:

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
| [`src/paths/`](src/paths/README.md) | NT path translation and file identity |
| [`src/snapshot/`](src/snapshot/README.md) | Process and system snapshots, with the process handle cache |
| [`src/history/`](src/history/README.md) | Counter rings and the ambient refresh |
| [`src/services/`](src/services/README.md) | Asynchronous adapters from controllers to components, with the busy guard and its coverage table |
| [`src/controllers/`](src/controllers/README.md) | Controllers with their generations, enablement tables and busy counts |
| [`src/ui/`](src/ui/README.md) | The Win32 views of `qinternals.exe`: main window, theme, icons, dispatcher, modal dialogs |
| [`src/ui_native/`](src/ui_native/README.md) | The undocumented UI interfaces that dark mode and the row descriptions use |
| `src/ui_thread_bans/` | A header force-included into UI and controller sources, where the blocking Win32 calls it lists fail to compile |
| `cmake/` | Target helpers, the MVC dependency check, and compiler and linker flags |
| `scripts/` | The gate and its checks, formatting and icon rendering |
| `.semgrep/` | Semgrep rules, each with its test file |
| `fuzz/` | libFuzzer targets, one directory each |
| `test/support/` | Shared test helpers |
| `test/planted/` | Planted violations, one per check, built and scanned only by the gate |
| `test/fixtures/` | Byte-exact test inputs |
| `assets/icons/` | Application and UI icons: SVG sources and rendered `.ico` files |
| `third_party/` | WIL and GoogleTest at pinned releases (`VERSIONS.txt`) |

## Documents

| Document | Covers |
|---|---|
| [`docs/building.md`](docs/building.md) | Requirements, presets, test lanes and the gate |
| [`docs/ci.md`](docs/ci.md) | CI jobs, runners, coverage and reruns |
| [`LICENSE`](LICENSE) | The Apache License 2.0 |
| [`NOTICE`](NOTICE) | Copyright and licenses of third-party components |
