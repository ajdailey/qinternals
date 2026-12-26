# Continuous integration

`.github/workflows/ci.yml` runs on every push to `main`, every pull request, every pushed `v*` tag
and on manual dispatch. A dispatch with `quick` set skips the `asan`, `fuzz`, `arm64-release` and
`arm64-test` gate parts (`gh workflow run ci.yml --ref <branch> -f quick=true`), and its summary
job is named `Gate (quick)`. Every job is skipped while the repository is private. A newer run of
the same event on the same ref cancels the running one. Actions are pinned by commit SHA, and every
checkout sets `persist-credentials: false`.

```text
part x5 (static, x64-debug, semgrep, asan, fuzz) ---------> gate
x64-release -----------------------------------------------> gate
            \--> native-access x2
             \-> emulated-stacks
arm64-release ---> arm64-test -----------------------------> gate
coverage ---> coverage-badge      push to main
```

The gate parts run `scripts\gate.ps1 -Ci -Part <part>`, each on its own runner from a clean
checkout; together they run every gate step but the GUI lane ([The gate](building.md#the-gate)).
`gate.ps1` checks that each step, or each build of a step, belongs to exactly one part. The
`windows-2025` parts install clang-format and clang-tidy 22.1.8 from PyPI into x64 Python 3.12 and
pass both executables' paths to the gate.

| Part | Runner | Gate steps | Quick |
|---|---|---|---|
| `static` | `windows-2025` | `format`; `clang-tidy` x64 and ARM64 | Runs |
| `x64-debug` | `windows-2025` | `build`, `test`, `admin` and `mvc` for x64 Debug | Runs |
| `x64-release` | `windows-2025` | `build`, `test` with the probe table, `admin`, `mvc` and `binskim` for x64 Release; uploads `build\x64-release` as `x64-release` and the BinSkim log as `binskim-x64-release` | Runs |
| `arm64-release` | `windows-2025` | `build` (cross-compiled, with the machine check), `mvc` and `binskim` for ARM64 Release; uploads `build\arm64-release` as `arm64-release` and the BinSkim log as `binskim-arm64-release` | Skipped |
| `arm64-test` | `windows-11-arm` | `test` with the probe table on the `arm64-release` artifact, natively; nothing compiles on this runner | Skipped |
| `semgrep` | `windows-2025` | `semgrep`, `planted` | Runs |
| `asan` | `windows-2025` | `asan` | Skipped |
| `fuzz` | `windows-2025` | `fuzz`, after building `qi_capture_test` alone for x64 Debug and running the tests that generate seeds ([Fuzz seeds](building.md#fuzz-seeds)); on failure uploads the crash inputs as `fuzz-artifacts` | Skipped |

Every part also runs `symbol-dlls`. A part fails when one of its builds did not run on its host.
The build artifacts leave out object files, libraries and the symbol DLLs and are kept 3 days.

| Job | Runners | Does |
|---|---|---|
| `gate` | `ubuntu-24.04` | Passes only when every part passed, or was skipped by a quick dispatch; runs when a part fails or is canceled, so it reports the failure |
| `native-access` | `windows-2022`, `windows-2025` | Runs the `native-access` and `admin` lanes (hosted runners are elevated) and, from the `x64-release` artifact, `SymbolEngineTest` and `SymbolFeedbackTest`, which load the shipped symbol DLLs, `SymbolDownloaderTest` and `SymbolServiceTest`, which include what the symbol cache's hold refuses, and `SignaturesTest`, `OpenFileTest` and `SystemFilesTest`, the cache-only signature checks and the file identity, with their full output; uploads the ctest logs as `native-access-<runner>`, with the output of every admin test in `admin-full.log`. Nothing builds on `windows-2022`: its MSVC 19.44 ignores `/std:c++23` |
| `emulated-stacks` | `windows-11-arm` | Runs the `x64-release` artifact's `qi.exe --version`, failing unless it prints `Process: x64 on ARM64`, then the stack-capture tests of `qi_native_test` and `qi_workers_test` (`StackCaptureTest`, `StackCaptureLockTest`, `HangWatchdogTest`, `DispatchWatchdogTest`, `ShutdownTest.JoinExpiry*`) emulated, which assert the unavailable text in place of frames ([Stack capture](../src/native/README.md#stack-capture)). Emulated tests run several times slower than native ones |
| `coverage` | `windows-2025` | Builds x64 Debug with `ci-build.ps1`, installs OpenCppCoverage 0.9.9.0 from its GitHub release after checking a pinned SHA-256, runs `scripts\coverage.ps1` ([Coverage](#coverage)) and uploads the Cobertura report as `coverage` |
| `coverage-badge` | `ubuntu-24.04` | Pushes to `main` only, after `coverage` passes: `.github/scripts/publish-badge.sh` runs `scripts/coverage-badge.py` on the report and commits `coverage.svg` as the only file on the `badges` branch, creating it as an orphan when missing. It skips a commit older than the one the branch measured unless that commit is the `main` head |
| `analyze` (`codeql.yml`) | `windows-2025`, `ubuntu-24.04` | CodeQL code scanning of `c-cpp` (no build) and `actions`, on pushes and pull requests to `main`, weekly and on dispatch |

Only `coverage-badge` has `contents: write`.

## Symbol DLL cache

The gate parts, `native-access` and `coverage` cache `build\symbol-dlls` under a key made from the
hash of `third_party/symbol_dlls/pins.txt`, so a run downloads them only after a pin changes or the
cache expires. `fetch-symbol-dlls.ps1` checks a restored cache against the pins ([Symbol
DLLs](building.md#symbol-dlls)).

No artifact holds `dbghelp.dll` or `msdia140.dll`: anyone can download an artifact of a
public repository, and Microsoft's terms decide how these files ship. A job that takes a build
artifact and needs them runs `fetch-symbol-dlls.ps1` and copies them beside the programs, as
`native-access` and `arm64-test` do. `emulated-stacks` runs without them: `qi.exe` there reports
symbols unavailable. An upload step added to a workflow must leave them out too.

## Test lists in the artifact

ctest lists each test executable's tests when it runs (GoogleTest discovery mode `PRE_TEST`), and
discovers again when a list is older than its executable, loading CMake's GoogleTest module from
the build runner's CMake path. The `x64-release` part's `test` step writes every list;
`native-access` sets each list's write time to the download time, so ctest reads the lists without
discovering. The `arm64-release` artifact holds no lists, as an x64 host cannot run the ARM64
executables: `arm64-test` discovers on the ARM64 runner, whose image has the same Visual Studio
CMake path. The absolute paths in the artifacts hold because hosted Windows runners check out to
the same path.

## Coverage

`scripts\coverage.ps1` runs `ctest --preset x64-debug` without the `admin`, `gui`,
`native-access` and `online` lanes under OpenCppCoverage, which covers the test executables ctest starts. Lines
count from sources under `src` and `apps`, except paths containing `\test\` or `\testing\` (the
test sources and `src\workers\testing`); `third_party`, `test` and `fuzz` are outside the scope.
The badge shows covered over instrumented lines, rounded down to one decimal. The script sets
`QI_UNDER_COVERAGE` for `qi_modules`, so `qi.exe`'s own row may read `image in memory differs`.

## Rerunning

| Command | Runs |
|---|---|
| `gh workflow run ci.yml --ref <branch>` | The workflow on a branch, `coverage-badge` excepted |
| `gh run rerun <run-id> --failed` | The run's failed jobs and the jobs that need them; `native-access`, `emulated-stacks` and `arm64-test` read the run's build artifacts while they are kept |
| `gh run rerun <run-id> --job <job-id>` | One job |
