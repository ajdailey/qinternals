# enrich

Facts looked up about files and addresses: `Enricher` reads the signature and the version of a file,
`SymbolEngine` names addresses through the `dbghelp.dll` and `msdia140.dll` shipped beside the
programs, and `SymbolDownloader` fetches PDBs from a symbol server into a cache. A core library over
`native`, `workers`, `paths` and `pe`. The trust, catalog, DbgHelp and WinHTTP calls are in `native`
([Signatures](../native/README.md#signatures), [Symbol session](../native/README.md#symbol-session),
[HTTPS GET](../native/README.md#https-get)).

`file_facts.h`, the values a controller may use (`FileFacts`, `Signature`, `Verdict`,
`VersionFacts`), is the model library `enrich_model`.

## Signature verdicts

`Judge` turns what Windows reported into a `Verdict`. The return code alone gives none: it is 0 for a
signature whose revocation status Windows could not find, a damaged signature has the code of no
signature, and the user's policy settings can change it. `kUnreadable` comes first, since a failed
read leaves the marks of a damaged signature.

| Verdict | When |
|---|---|
| `kVerified` | Code 0, every certificate below the roots has a revocation answer, and the chains of the signer and of the time stamp report no error |
| `kRevocationUnknown` | The same without an answer for each certificate, or a code that says only that: the two revocation bits are the only chain errors. `Signature::mode` tells a check that did not ask the servers from servers that gave no answer |
| `kUnsigned` | A code of no signature with no signer, no certificate table in the file and no catalog that lists it |
| `kDamagedSignature` | The same code with any of the three, or a code or last error for bytes that do not decode (`CRYPT_E_BAD_MSG`, ASN.1): the file has a signature that cannot be read whole, or the catalog has |
| `kRevoked` | A code that says so, or a chain that does under any code |
| `kNotTrusted` | Every other code, with the code and a `TrustProblem`; also code 0 with an untrusted root, a missing issuer, a blocked certificate or any other error in a chain but the two revocation bits (`Signature::chain_errors`, set where the chain is the reason): the user's policy can make Windows accept an expired certificate |
| `kUnreadable` | The file or the catalogs could not be read, or memory ran out: `Signature::error`. With a code of no signature, Windows' last error tells it: any but the three for no signature and those for bytes that do not decode |
| `kChanged` | The identity of the file differs after the check. The content can be the same: a rename, a new link or an attribute change also moves the change time |
| `kNotChecked` | A lazy request for a file on a share |

`kRevocationUnknown` must never be shown as plain "verified". The signer's name is proof of nothing
under another verdict than the first two.

## Version facts

`ReadVersionFacts` gives company, description, product and file version. It reads the first 64 KiB of
the file, the resource directory and the version resource, never the whole file. A file that is no
PE image or has no version resource has empty facts.

The three strings come from one string table, so they never mix languages. `pe::LanguageRank` gives
the order: US English, another English, no language, then the file's own order. It chooses the
version resource among one per language, then the first string table in it that holds one of the
strings; the user's language plays no part. Spaces around a string are left out, and a string of
spaces is none. The file version is the fixed `a.b.c.d`; without it, the `FileVersion` string of
that table.

Signer names and version strings are their author's choice, so each control character becomes a
space.

## Enricher

`Request` takes a path, the facts wanted, a `RevocationMode` and a priority, and returns at once.
`done` gets the facts on an I/O-pool thread. A check opens the file once and reads the identity, the
signature, the version and the identity again through that open.

| Rule | Behavior |
|---|---|
| One file, one check | Requests for one path and mode wait for one check. A check whose file another one is reading, under any name, joins it when that one gives every fact it wants. A normal check joins no lazy one, which background mode can hold up without end: the file is then read twice |
| Kept answers | In memory for the life of the object, by `paths::FileIdentity`, for at most 8,192 files; the file used longest ago makes room |
| Modes | An online verdict answers a cache-only request, never the reverse |
| Not kept | An online verdict a server can change: revocation unknown, an issuer missing, a root not trusted (Windows downloads both issuers and roots). A `TrustProblem::kOther`, which a check that failed itself gives too. Also a file that could not be read, changed or was not checked |
| Priority | Normal requests first. `kLazy` ones read the file in background mode, with no lock taken in it, and do not open a file on a share ([`paths::OnShare`](../paths/README.md#shares)) |
| `Drop` | Forgets a request. Its check does not start when nobody else waits for it |

No lock is held across a check, a call of `done` or its end. When no thread can start for the check or
the answer, `done` gets that error on the thread that tried, except the `done` of the `Request` that
throws it. It is destroyed uncalled when its request is dropped, when the shutdown overtakes it, or
for lack of memory.

A file patched at the same size with its last write time set back is checked again: the identity
holds the change time. A rename, a new link or an attribute change also costs a new check.

### Threads and shutdown

Every check runs on a `qi-verify-<n>` thread (`Workers::DedicatedAbandonable`), a cache-only one too:
a signature check cannot be interrupted. Online, Windows gives each certificate chain 20 s and a
missing issuer 15 s more, the signer's and the time stamp's chain each, so a check can take 40 s or
more. A file of 383 MB took 1.1 to 1.9 s, and a slow disk takes longer. Either can pass the shutdown's
5 s join bound.

- At most 4 checks run at once: four threads checked 3,472 files in 10 to 12 s, one in 31 to 47 s. At
  most 3 of them are lazy, so a request the user makes finds a thread while servers that do not
  answer hold the lazy ones.
- Shutdown step 2 drops every waiting request. A check still running is left to end with the
  process, with the exit code unchanged ([workers
  README](../workers/README.md#abandonable-threads)).
- A `qi-verify` thread uses only what it shares, never the `LogSink`, and `Workers` only until step 2.

## Symbol engine

`MakeProgramSymbolEngine(early, workers, log)` runs once per process, on a worker, and returns one
of:

| Implementation | Chosen when | `Find` |
|---|---|---|
| `BundledDbgHelp` | The two pinned DLLs loaded from the program's folder and a session opened | The symbol or the failure, on an I/O-pool thread |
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

`info()` holds the folder and the two file versions, or the reason. About,
`qi --version` and the diagnostics bundle show it ([startup README](../startup/README.md#about-facts)).

DbgHelp is single-threaded. `BundledDbgHelp` queues the requests and keeps at most one `symbol
lookup` task on the I/O pool: it answers one request, then submits the next. No lock is held across
a DbgHelp call, and a long queue never holds more than one pool thread. When no task can be
submitted, the caller whose request failed gets the exception and the engine submits again for the
others; when that fails too, the requests waiting then get the failure, and one their `done` makes
meanwhile waits for the next `Find`. Requests still queued at the shutdown are destroyed with the
engine, uncalled. Destroy the engine after the workers' shutdown, since a task can still run after
`done`.

A lookup searches the image's folder, then the cache folder of the PDB the image names. Given a
`SymbolDownloader` (`qinternals.exe` passes one, `qi.exe` none) whose config names a server, a
request whose PDB is in neither leaves the queue while the downloader fetches it, once per request,
and comes back to the queue, in its place by id, when the fetch ends; a failed fetch leaves the
lookup to the image's exports. An image on a share is never read for its PDB name.

`FoundSymbol::source` says where a name came from. `kExports` is the nearest export, which can belong
to another function: show it as such.

## Symbol server

`SymbolDownloader` fetches the PDB of a `PdbKey` (the file name the image's CodeView record gives,
checked by `IsPlainFileName`, which also refuses reserved device names, and the key `<GUID><age>`) into the cache folder, laid out as a local
symbol store: `<cache>\<name>\<key>\<name>`. `dbghelp.dll` reads that folder as a plain search path
folder; `symsrv.dll` is never asked to download. Nothing leaves the computer unless the request's
`SymbolServerConfig` names a server. No view asks for symbols by itself yet: the one request is
Options > Symbols' Test.

| Rule | Behavior |
|---|---|
| Server | `https://` only, without user information, query or fragment (`CheckServerUrl`) |
| Request | `GET <server>/<name>/<key>/<name>`, user agent `QInternals/<version>`; no `index2.txt`, compressed `.pd_` or `file.ptr`, so a 404 is "not on the server" |
| Transport | `HttpsGet` ([native](../native/README.md#https-get)): the system's proxy, no credentials, `https://` redirects only, the limits there |
| Check | The download goes to `qi-download-<pid>-<n>.partial` in the cache folder, created new, and is renamed by handle into the layout only once `pe::IsPdbFor` holds; otherwise it is deleted and the failure is `ERROR_INVALID_DATA`, logged at WARN. A PDB found in the cache is checked the same way before it is used; another PDB under its key is deleted and downloaded again |
| One at a time | One transfer per downloader; a request for a PDB a running or queued request is fetching, with the same config, joins it |
| Cancel | `Cancel(id)` answers that request at once; a transfer no other request waits for stops, and its partial file is deleted |
| Cache folder | A full drive path without `;` (`CheckCacheFolder`), opened as a `native::PrivateFolder` ([native](../native/README.md#private-folders)): a missing one is created owner-only; an existing one keeps its security but is refused, with the reason, when another account owns it or can write in it. A chosen one (`SymbolServerConfig::chosen`) is refused too when another account can rename a folder above it. Every folder and file below it is created and opened by handle, a junction or link refused at each level |
| Held for the lookup | `FetchedPdb::hold` keeps the cache folder, the two folders below it and the checked PDB open, the PDB shared for read only, until the lookup that opens it by path returns: the engine holds it across its `Find`, and Test passes it into its lookup's callback, so a stopped Test still holds it until the lookup ends |
| PDB in use | A PDB held open by a reader (DbgHelp, here or in another QInternals) is not replaced: the rename into place fails with `STATUS_ACCESS_DENIED` or `STATUS_SHARING_VIOLATION`, the downloader reads the cache again and uses the PDB there when it is the one asked for, otherwise fails with `ERROR_SHARING_VIOLATION` ("in use"). Any other rename failure is returned as it is. The partial file is deleted, the PDB in place left whole |
| Leftovers | `RemoveLeftovers` deletes `qi-download-<digits>-<digits>.partial` files not written for 2 minutes: a transfer writes at least once per receive limit, so a younger one can be another program's download. Other files are never leftovers |
| Clear | `ClearSymbolCache` deletes `<name>\<key>\<name>` files, the folders they leave empty and leftovers; other files stay, and a junction or link is not followed |

No log line names the server or its host: Save Diagnostics bundles the log. `HttpsGet`'s errors name
the call and the status only; `SymbolService` adds the host for the dialog after it has logged.

### Download thread and shutdown

The transfer runs in the I/O-pool task `symbol download`. Shutdown step 2 stops its token, which
stops the transfer: the worker wakes, closes the request handle and returns once WinHTTP reports
the close, at most 4 s later ([native](../native/README.md#https-get)), so step 3 joins the thread
within its bound (`TheShutdownEndsTheWaitForASilentServer`). The request waiting
then gets `ERROR_CANCELLED`; requests still queued are destroyed with the downloader, uncalled.
Destroy the downloader after the workers' shutdown and after the engine that uses it.

## Testing

`SymbolEngineTest`, `SymbolFeedbackTest` and `SymbolDownloaderTest` run on the shipped DLLs, copied
beside the test executable. No test here uses the network: the downloads go through a fake
transport, or to a loopback listener that never answers. The online checks are
[`SignaturesOnlineTest`](../native/README.md#tests) and `SymbolServerOnlineTest`.

| Test | Guards |
|---|---|
| `JudgeTest`, `CanKeepTest` | Each verdict from the codes, the last error and every chain error bit, and which are kept |
| `VersionFactsTest` | The language order among string tables and among version resources, strings of spaces, the fixed version before the string, the size of the reads of an 8 GiB file, files without a version |
| `FactsCacheTest`, `CheckQueueTest` | The bound and the two modes; the order of the checks, the lazy limit, joining across files and priorities, and dropping |
| `EnricherTest`, `EnricherThreadTest` | Over fake files: a shared check, a replaced file, the mode rule, a network failure, a file written meanwhile, a share, a dropped request, a normal request beside a lazy check, background mode for the reads alone, no thread for a check or an answer |
| `EnricherShutdownTest` | A check held at the shutdown is left behind with no WARN, and its late return touches nothing; an answer refused as the shutdown begins is destroyed with no lock held; idle threads end |
| `SystemFilesTest` | Cache only: a system program signed in a catalog, the shipped `dbghelp.dll`, copies of it whose certificate table does not decode or is cut short, a copy of the program with a table that does not decode, an unsigned image |
| `TheDllsLoadFromTheProgramFolder` | The folder, the versions and, after a lookup, one loaded copy of each DLL |
| `ASessionAndALookupNeedNoSymSrv` | The program's folder holds no `symsrv.dll`, a lookup reads the PDB, and no `symsrv.dll` is loaded |
| `AMissingDllMakesItUnavailable`, `AChangedDllMakesItUnavailable` | Each DLL in turn: the reason names it, and no copy from elsewhere loads |
| `PlantedDllsAreNotLoaded` | In a child process under the loader rules, a copy of the test in a temporary folder: DLLs planted in the program's folder, the current folder and on `PATH` do not load by name, a lookup uses the shipped copies, and the `DBGHELP_*` variables are gone. A control loads the planted DLLs before the rules apply |
| `RefusesAnImageOnAShareOrInAFolderWithASemicolon`, `AFailedLookupNamesTheSymbolsLoaded` | What `Find` refuses, and what its error says |
| `NamesAnAddressFromThisProgramsPdb` | The name, offset and source of a function in the test's own PDB |
| `AFailedThreadStartLeavesTheOtherRequestsGoingOn`, `WithNoThreadEveryWaitingRequestGetsTheFailure` | A failed submission: its caller gets the exception and no answer, the others an answer |
| `ASessionWithTheFeedbackSettingHiddenNamesAnAddress`, `RegistrationsFindsAProviderOfThisProcess` | With the setting hidden, lookups work and the DLL's feedback event provider is not registered by this process; the check finds a provider the test registers |
| `TheRedirectCoversNeitherTheLoadsNorAFailedOpen` | `HKLM` is the real one at every DLL load, the symbol DLLs' and others', and after an `Open` that fails |
| `ALateSessionOpensOnlyWithTheSettingOff` | The second read of the setting: on, nothing is opened |
| `AnswersEveryRequestOfSeveralCallers` | Concurrent callers, with a failing request between the others |
| `SymbolServerTest` | Each URL and cache folder problem, the key text, the file names refused, reserved device names, the host, the request URL |
| `SymbolDownloaderTest` | Over a fake transport: the checked PDB kept owner-only and read from the cache after; no request without a server; another PDB, no PDB, a 404 and a failure leave nothing; Cancel and the shutdown during a transfer that never ends; a joined request and one transfer at a time; another PDB in the cache replaced; while the hold of a download, a cache hit or `Cached()` lives, the PDB refuses a rename and a delete and its folders a rename, and once it is released each renames; leftovers, a foreign `.partial` file kept, and Clear Cache. Through WinHTTP, to a listener that never answers: Cancel and the shutdown end the wait; an `http://` URL is refused. The engine fetches the PDB of a copy of the test program and reads the cache on the next lookup; a request made while failures are answered waits (`ARequestMadeWhileFailuresAreAnsweredWaits`) |
| `SymbolServerOnlineTest` (`online`) | `ntdll.pdb` of this system's `ntdll.dll` from Microsoft's server, checked, kept, and named in a lookup |
| `HandlesAndModulesReturnToTheirStart` | After the engine is destroyed: no symbol DLL loaded without a lookup, `msdia140.dll` alone after one; handle and module counts unchanged by a second engine |
