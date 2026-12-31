# Building QInternals

## Requirements

Building needs Windows on x64 with:

- Visual Studio Build Tools 2026: the x64 and ARM64 C++ build tools and their Spectre-mitigated
  libraries
- clang-format and clang-tidy 22.1.8: `pip install clang-format==22.1.8 clang-tidy==22.1.8` into a
  Python environment or virtual environment (not `--target`, whose wrapper executables do not run).
  The developer environment puts the Build Tools LLVM copy, another version, first on PATH when
  the C++ Clang tools are installed: then pass the 22.1.8 executables with `-ClangFormat` and
  `-ClangTidy` to the scripts and `-DQI_CLANG_FORMAT=<path>` to CMake
- CMake 3.28 or later and Ninja
- Git, and a clone rather than a source archive (see [SourceLink](#sourcelink))
- For the gate, x64 Python 3.12 or later, which runs Semgrep and the GUI lane's trace check
- For a traced GUI lane only, the Windows Performance Toolkit's `xperf`

## Single builds

```powershell
scripts\fetch-symbol-dlls.ps1
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release
```

The presets are `x64-` or `arm64-` followed by `debug`, `release`, `asan` or `fuzz`; each builds
into `build\<preset>`. Run them from a developer prompt for the target architecture:

| Presets | Prompt |
|---|---|
| `debug`, `release` | `vcvarsall.bat amd64 -vcvars_spectre_libs=spectre` (`amd64_arm64` for ARM64); configure fails without the Spectre-mitigated libraries |
| `asan`, `fuzz` | The same without `-vcvars_spectre_libs`: the Spectre library directory has no sanitizer runtimes |

The `fuzz` presets build only the fuzz targets. Release builds use link-time code generation.

Every build first formats the C++ sources with clang-format 22.1.8; `-DQI_CLANG_FORMAT=<path>`
selects the executable. `scripts\format.ps1` formats them without building.

Configure fails when:

- clang-format is missing or another version;
- the compiler is not MSVC `cl` (clang-cl ignores the UI-thread bans);
- a core target links a UI library, or a target other than `ui` links `ui_native`;
- a symbol DLL is missing from `build\symbol-dlls` or is not the pinned one, except in the `fuzz`
  presets ([Symbol DLLs](#symbol-dlls));
- a target helper is given a source extension outside `cmake/cpp_extensions.txt` (exact case).

### Symbol DLLs

`scripts\fetch-symbol-dlls.ps1` downloads the DLLs for x64 and ARM64 into `build\symbol-dlls`:

| DLL | From |
|---|---|
| `dbghelp.dll` | NuGet `Microsoft.Debugging.Platform.DbgEng` |
| `msdia140.dll` | The DIA SDK package of Visual Studio 2026, from Visual Studio's download host; not the copy in the DbgEng package |

`third_party/symbol_dlls/pins.txt` pins the packages and the DLLs by SHA-256, and each DLL must carry a
valid signature of Microsoft Corporation. With every pinned file in the cache the script downloads
nothing. The gate and `ci-build.ps1` run it themselves.

Every preset but `fuzz` copies the architecture's DLLs and `symbol-dlls-license.rtf`, the terms the
NuGet package links, beside the executables in `build\<preset>\bin`. The hashes are compiled into the
programs, which load no other file. `symsrv.dll` is not shipped: the programs download PDBs
themselves ([enrich README](../src/enrich/README.md#symbol-server)).

To move to another version, change the package and file lines in `pins.txt` together and compare the
packages' license terms with the file. The DIA SDK's line comes from the `Microsoft.VisualCpp.DIA.SDK`
entry of the `VisualStudio.vsman` that `https://aka.ms/vs/18/stable/channel` names.

### SourceLink

Each PDB's SourceLink names the commit `git rev-parse HEAD` reports at configure time, and
configure warns when the tree has uncommitted changes. A tree that is not the top of its own
checkout takes the commit from `-DQI_SOURCE_COMMIT=<sha>`. Without it, configure warns, the PDBs
carry no SourceLink, and the gate's `binskim` step fails.

## Tests

The test presets named like a build preset leave out three lanes, which have x64 presets of their own:

| Lane | Presets | Needs |
|---|---|---|
| `admin` | `x64-debug-admin`, `x64-release-admin` | An elevated prompt |
| `gui` | `x64-debug-gui`, `x64-release-gui` | An interactive desktop |
| `online` | `x64-debug-online`, `x64-release-online` | The Internet: one signature check that asks the certificates' servers, host names from DNS, and a symbol file from Microsoft's symbol server |

Neither the gate nor CI runs the `online` lane, so no test depends on the network. The gate runs the
GUI lane elevated. For the standard-user pass, run `x64-release-gui` from a prompt
that is not elevated.

## The gate

```powershell
scripts\gate.ps1
```

The gate enters the developer environments itself, runs these steps in order and stops at the first
failure. Every preset builds from an empty directory.

| Step | Checks |
|---|---|
| `format` | clang-format 22.1.8 over `src`, `apps`, `test` and `fuzz`; no clang-format or clang-tidy configuration below the root; no file there with an extension outside `cmake/cpp_extensions.txt` and `cmake/other_extensions.txt` |
| `symbol-dlls` | `fetch-symbol-dlls.ps1`: the cached DLLs are the pinned ones, or are downloaded and checked |
| `clang-tidy` | `.clang-tidy` over the x64 and ARM64 Debug compile databases, each parsed for its own target (`scripts\clang-tidy.ps1 -Arch`), so every host checks both the `_M_X64` and `_M_ARM64` code; every finding is an error |
| `build` | x64 Debug, x64 Release and ARM64 Release; the ARM64 executables are ARM64 |
| `test` | The x64 tests outside the `admin`, `gui` and `online` lanes, and the output of `qi.exe`; on an ARM64 host, the ARM64 Release tests and `qi.exe` output instead. Then prints the probe table of the Release build |
| `admin` | The `admin` lane, x64 Debug and Release; fails when the shell is not elevated |
| `gui` | The `gui` lane, x64 Debug and Release ([GUI lane](#gui-lane)) |
| `gui-stalls` | The stalls and GDI counts of a traced GUI lane ([Traced GUI lane](#traced-gui-lane)) |
| `mvc` | `qi.exe` and the core test executables import no UI library |
| `semgrep` | The rules in `.semgrep/` pass their own tests, then find nothing in the sources; `nosemgrep` comments suppress nothing |
| `planted` | Each violation in `test/planted/` fails its check |
| `asan` | x64 build and tests with AddressSanitizer |
| `fuzz` | Each fuzz target runs for 60 s from its seeds ([Fuzz seeds](#fuzz-seeds)) |
| `binskim` | No BinSkim error or warning in `qi.exe` and `qinternals.exe`, x64 and ARM64 Release |

On an ARM64 host, `clang-tidy`, `admin`, `gui`, `gui-stalls`, `asan` and `fuzz` print `x64 host
only` and do not run: they run x64 test executables, which an ARM64 host runs emulated, and
clang-tidy gives the same result on an x64 host. The gate there tests the ARM64 build natively. CI
runs the x64 stack-capture tests emulated on an ARM64 runner ([Continuous integration](ci.md)).

The first run downloads Semgrep from PyPI and BinSkim from NuGet into `build\tools` and the symbol
DLLs into `build\symbol-dlls`, each checked against a pinned hash.

| Option | Effect |
|---|---|
| `-ClangFormat`, `-ClangTidy`, `-Python` | Select the tools |
| `-FuzzSeconds <n>` | Runs each fuzz target for `n` seconds, 60 (the default) or more |
| `-Skip <step>` | Leaves steps out for local iteration; the gate then ends with `INCOMPLETE` instead of `PASS` |
| `-Ci` | Every step but the GUI lane. Refuses `-Skip` |
| `-Ci -Part <part>` | One CI part: the steps, and the builds within each step, that the part lists in `gate.ps1` (`$parts`), for a CI job of its own ([Continuous integration](ci.md)). Fails when one of them did not run on this host |

Every run first checks the part table: each step, or each build of a step, belongs to exactly one
part, except `symbol-dlls`, which every part runs, and the GUI lane's two steps, which no part
runs. A step missing from the table fails the gate. Without `-Part` the gate runs every step in one
process.

When every step but `gui` is skipped and `build\x64-debug` and `build\x64-release` both hold
`qi_ui_gui_test.exe`, `build` brings those two builds up to date without configuring them and prints
each test executable's write time and SHA-256.

### Semgrep rules

Each rule in `.semgrep/` is one file with a test file beside it, and its message states what to do
instead. To add a rule:

- Name each exception in the rule's `paths.exclude` with its reason, as one file where one is
  enough. Exclude tests only where a test needs the call.
- Match a call with a regex, its arguments in a lookahead: the filters for comments and strings drop
  a match that overlaps one. A call pattern misses a call in parentheses after a declared name, such
  as `unique_hfile file(CreateFileW(...))`, in a lambda's capture and in a macro's body. Semgrep parses
  each file in which the rule's words occur, and one it cannot parse in full fails the scan.
- Add a planted violation under `test/planted/semgrep/` and its case to `scripts\check-planted.ps1`:
  a line that fires and, for each excluded path, a file the rule skips.

### Fuzz seeds

Each target starts from the committed seeds in `fuzz\<target>\corpus` and the seeds unit tests
write to `build\<preset>\fuzz-seeds\<target>` (`etw_payload` and `qic_load`), taken from every
build directory. The step prints the number of seed files per target and fails when a generated seed
is not in the target's corpus. The `fuzz` CI part, which has no test build, first builds
`qi_capture_test` for x64 Debug and runs the tests that write the seeds. After `-Skip test` on a clean
tree there are no generated seeds, and the committed ones are used alone.

### GUI lane

The lane opens windows on the session's desktop and checks theme switches, modal stacking, GDI and
USER counts and UI Automation names. No UI task may run over 100 ms outside a window's first show;
QInternals' own handlers inside the first show do count.

The gate turns the display on and holds it on through the lane, without changing a power setting
(`scripts\display-common.ps1`). With the display off, the GPU powers down between paints, and a
paint that wakes it holds the UI thread for about half a second. A lane run by `ctest` has no such
hold.

The gate first waits, up to 5 minutes, until Defender (`MsMpEng`) uses under 1.5 s of CPU in each of
two consecutive 5 s samples. On timeout it runs anyway.

### Traced GUI lane

With `QI_TRACE_DIR` set, a WPR trace in `QI_TRACE_DIR\gui` records the lane with Win32k GDI handle
events. A stall then goes to a file instead of failing its test, and a GUI test failure fails the
gate only after both presets and `gui-stalls` have run. When WPR does not start (another WPR session
runs, or the shell is not elevated), the lane runs untraced: a stall fails its test, and
`gui-stalls` checks nothing.

`gui-stalls` runs `scripts\gui_stalls_test.py` and `scripts\gui_stalls_chain_test.py`, then
`scripts\gui_stalls.py` on the trace:

- A stall passes when at most 100 ms remain after its first-show time and the UI thread's GPU waits
  are subtracted. A GPU wait is a GPU form on the UI thread's blocking stack, or part of a lock or
  surface wait up to its release: the overlap with a GPU wait of the releasing thread (chained), or the
  wait released from another process's graphics work (system graphics) or from a DPC in the
  graphics kernel (GPU completion); detail in [Stall check](../src/ui/docs/stall-check.md).
- Each stall is printed with its remainder and its GPU wait time by form, and each part counted by
  its releasing thread with its wait's length, the releasing threads and their releasing frames.
  A failing stall also prints the stack and releasing thread of its longest other wait.
- For each GDI count that moved, it lists the objects whose ownership by the process changed since
  the guard, with the net change.
- The summary counts the stalls that pass only through chained waits and gives the trace's
  dropped-event count. With events dropped, or no count given, no part of a wait counts by its
  releasing thread, and the summary says so.

`gui_stalls.py` dumps each process's first seconds (where it places the steady clock), then each
stall and each drift with 1 s on either side, so disk use grows with the stall count, not the run's
length. `--max-seconds S` bounds the dumped trace time (about 0.3 GB a second); a stall it leaves
out fails as `not placed: outside the dumped windows`.

A pass with no GDI drift and no stall passing only through chained waits deletes the trace;
otherwise it is kept.
