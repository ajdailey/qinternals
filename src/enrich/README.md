# enrich

Facts looked up about files and addresses. This version names addresses: `SymbolEngine` over the
`dbghelp.dll`, `symsrv.dll` and `msdia140.dll` shipped beside the programs. A core library over
`native`, `workers` and `pe`; the DbgHelp calls are in `native` ([Symbol
session](../native/README.md#symbol-session)).

## Symbol engine

`MakeProgramSymbolEngine(early, workers, log)` runs once per process, on a worker, and returns one
of:

| Implementation | Chosen when | `Find` |
|---|---|---|
| `BundledDbgHelp` | The three pinned DLLs loaded from the program's folder and a session opened | The symbol or the failure, on an I/O-pool thread |
| `UnavailableSymbolEngine` | Anything else; logged at WARN | The reason, before `Find` returns |

A caller uses the answer and never asks which it holds. There is no fallback to another
`dbghelp.dll`: with a DLL missing or changed, symbols are unavailable.

Each entry point calls `OpenEarlySession` before it starts a thread. With the Windows Kits feedback
setting on, it opens the session there, hiding the setting from `dbghelp.dll` ([native
README](../native/README.md#windows-kits-feedback-setting)), and the engine logs that at INFO. With
the setting off it returns `FeedbackOff`, and the start-up worker reads the setting again before it
opens the session: when it has been turned on meanwhile, symbols are unavailable with that reason,
since other threads run and it cannot be hidden. A setting turned on while the DLLs load is not
seen.

`info()` holds the folder and the three file versions, or the reason. About,
`qi --version` and the diagnostics bundle show it ([startup README](../startup/README.md#about-facts)).

DbgHelp is single-threaded. `BundledDbgHelp` queues the requests and keeps at most one `symbol
lookup` task on the I/O pool: it answers one request, then submits the next. No lock is held across
a DbgHelp call, and a long queue never holds more than one pool thread. When no task can be
submitted, the caller whose request failed gets the exception and the engine submits again for the
others; when that fails too, they get the failure. Requests still queued at the
shutdown are destroyed with the engine, uncalled. Destroy the engine after the workers' shutdown,
since a task can still run after `done`.

`FoundSymbol::source` says where a name came from. `kExports` is the nearest export, which can belong
to another function: show it as such.

## Testing

`SymbolEngineTest` and `SymbolFeedbackTest` run on the shipped DLLs, copied beside the test
executable.

| Test | Guards |
|---|---|
| `TheDllsLoadFromTheProgramFolder` | The folder, the versions and, after a lookup, one loaded copy of each DLL |
| `AMissingDllMakesItUnavailable`, `AChangedDllMakesItUnavailable` | Each DLL in turn: the reason names it, and no copy from elsewhere loads |
| `PlantedDllsAreNotLoaded` | In a child process under the loader rules, a copy of the test in a temporary folder: DLLs planted in the program's folder, the current folder and on `PATH` do not load by name, a lookup uses the shipped copies, and the `DBGHELP_*` variables are gone. A control loads the planted DLLs before the rules apply |
| `RefusesAnImageOnAShareOrInAFolderWithASemicolon`, `AFailedLookupNamesTheSymbolsLoaded` | What `Find` refuses, and what its error says |
| `NamesAnAddressFromThisProgramsPdb` | The name, offset and source of a function in the test's own PDB |
| `AFailedThreadStartLeavesTheOtherRequestsGoingOn`, `WithNoThreadEveryWaitingRequestGetsTheFailure` | A failed submission: its caller gets the exception and no answer, the others an answer |
| `ASessionWithTheFeedbackSettingHiddenNamesAnAddress`, `RegistrationsFindsAProviderOfThisProcess` | With the setting hidden, lookups work and the DLL's feedback event provider is not registered by this process; the check finds a provider the test registers |
| `TheRedirectCoversNeitherTheLoadsNorAFailedOpen` | `HKLM` is the real one at every DLL load, the symbol DLLs' and others', and after an `Open` that fails |
| `ALateSessionOpensOnlyWithTheSettingOff` | The second read of the setting: on, nothing is opened |
| `AnswersEveryRequestOfSeveralCallers` | Concurrent callers, with a failing request between the others |
| `HandlesAndModulesReturnToTheirStart` | After the engine is destroyed: no symbol DLL loaded without a lookup, `msdia140.dll` alone after one; handle and module counts unchanged by a second engine |
