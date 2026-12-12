# Continuous integration

`.github/workflows/ci.yml` runs on every push to `main`, every pull request, every pushed `v*` tag
and on manual dispatch. Every job is skipped while the repository is private. A newer run of the
same event on the same ref cancels the running one. Actions are pinned by commit SHA, and every
checkout sets `persist-credentials: false`.

```text
gate x2
build ------> native-access x2
          \--> emulated-stacks
coverage ---> coverage-badge      push to main
```

| Job | Runners | Does |
|---|---|---|
| `gate` | `windows-2025`, `windows-11-arm` | Installs clang-format and clang-tidy 22.1.8 from PyPI into x64 Python 3.12 and passes both executables' paths to `scripts\gate.ps1 -Ci`: every gate step but the GUI lane ([The gate](building.md#the-gate)). On the ARM64 runner it tests the ARM64 Release build natively and leaves clang-tidy, admin, asan and fuzz to `windows-2025` ([The gate](building.md#the-gate)); it runs Python and the tools from PyPI emulated, as Semgrep and clang-tidy have no ARM64 Windows wheels. Uploads the BinSkim log as `binskim-<runner>` and, on failure, the fuzz crash inputs as `fuzz-artifacts-<runner>` |
| `build` | `windows-2025` | `scripts\ci-build.ps1 -Preset x64-release -ListTests`; uploads `build\x64-release` without object files and libraries as `x64-release`, kept 3 days |
| `native-access` | `windows-2022`, `windows-2025` | Runs the `native-access` and `admin` lanes (hosted runners are elevated) from the `x64-release` artifact; uploads the ctest logs as `native-access-<runner>`. Nothing builds on `windows-2022`: its MSVC 19.44 ignores `/std:c++23` |
| `emulated-stacks` | `windows-11-arm` | Runs the `x64-release` artifact's `qi.exe --version`, failing unless it prints `Process: x64 on ARM64`, then the stack-capture tests of `qi_native_test` and `qi_workers_test` (`StackCaptureTest`, `StackCaptureLockTest`, `HangWatchdogTest`, `DispatchWatchdogTest`, `ShutdownTest.JoinExpiry*`) emulated, which assert the unavailable text in place of frames ([Stack capture](../src/native/README.md#stack-capture)). Emulated tests run several times slower than native ones |
| `coverage` | `windows-2025` | Builds x64 Debug with `ci-build.ps1`, installs OpenCppCoverage 0.9.9.0 from its GitHub release after checking a pinned SHA-256, runs `scripts\coverage.ps1` ([Coverage](#coverage)) and uploads the Cobertura report as `coverage` |
| `coverage-badge` | `ubuntu-24.04` | Pushes to `main` only, after `coverage` passes: `.github/scripts/publish-badge.sh` runs `scripts/coverage-badge.py` on the report and commits `coverage.svg` as the only file on the `badges` branch, creating it as an orphan when missing. It skips a commit older than the one the branch measured unless that commit is the `main` head |
| `analyze` (`codeql.yml`) | `windows-2025`, `ubuntu-24.04` | CodeQL code scanning of `c-cpp` (no build) and `actions`, on pushes and pull requests to `main`, weekly and on dispatch |

Only `coverage-badge` has `contents: write`.

## Test lists in the artifact

ctest lists each test executable's tests when it runs (GoogleTest discovery mode `PRE_TEST`), and
discovers again when a list is older than its executable, loading CMake's GoogleTest module from
the build runner's CMake path. `ci-build.ps1 -ListTests` writes every list after the build;
`native-access` sets each list's write time to the download time, so ctest reads the lists without
discovering. The absolute paths in the artifact hold because hosted Windows runners check out to
the same path.

## Coverage

`scripts\coverage.ps1` runs `ctest --preset x64-debug` without the `admin`, `gui` and
`native-access` lanes under OpenCppCoverage, which covers the test executables ctest starts. Lines
count from sources under `src` and `apps`, except paths containing `\test\` or `\testing\` (the
test sources and `src\workers\testing`); `third_party`, `test` and `fuzz` are outside the scope.
The badge shows covered over instrumented lines, rounded down to one decimal.

## Rerunning

| Command | Runs |
|---|---|
| `gh workflow run ci.yml --ref <branch>` | The workflow on a branch, `coverage-badge` excepted |
| `gh run rerun <run-id> --failed` | The run's failed jobs and the jobs that need them; `native-access` reads the run's `x64-release` artifact while it is kept |
| `gh run rerun <run-id> --job <job-id>` | One job |
