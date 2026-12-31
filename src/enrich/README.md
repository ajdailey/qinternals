# enrich

Facts looked up about files and addresses: `Enricher` reads the signature, the version and the packer
sign of a file, `SymbolEngine` names addresses through the `dbghelp.dll` and `msdia140.dll` shipped
beside the programs, `SymbolDownloader` fetches PDBs from a symbol server into a cache, and
`AddressNames` looks up the host names of IP addresses. A core library over `native`, `workers`,
`paths`, `pe` and the `snapshot_model` values. The trust, catalog, DbgHelp and WinHTTP calls are in
`native` ([Signatures](../native/docs/signatures.md), [Symbol
session](../native/docs/symbols.md#symbol-session), [HTTPS
GET](../native/docs/symbols.md#https-get)).

`file_facts.h` and `address_name.h`, the values a controller may use (`FileFacts`, `Signature`,
`Verdict`, `VersionFacts`, `PackedSign`, `AddressName`), are the model library `enrich_model`.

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
| `kChanged` | The identity of the file differs after the check. The content can be the same: a rename, a new link or an attribute change also moves the change time. For a process, also an image path that changed during the check |
| `kNotChecked` | A lazy request for a file on a share, or a path a process states in another form than a local drive's |
| `kImageDiffers` | A process's image in memory differs from its file ([Image in memory](#image-in-memory)); above every other verdict. Never for a process known to be secure, whose memory is not read |
| `kPartlyCompared` | In place of `kVerified` and `kRevocationUnknown` when a process has more mappings of its file than are compared and none compared differs. `Signature::revocation_known` tells the two apart, and `Signature::image` holds the error of a compared mapping, if any |

`kRevocationUnknown` must never be shown as plain "verified". The signer's name is proof of nothing
under another verdict than the first two and `kPartlyCompared` (`SignerKnown`). Only the first two
trust the file (`TrustsFile`): a notice of any other has the warning mark, and a list sorts it before
the trusted ones.

## Version facts

`ReadVersionFacts` gives company, description, product and file version. It reads the first 64 KiB of
the file, the resource directory and the version resource, never the whole file. A file that is no
PE image or has no version resource has empty facts.

The three strings come from one string table, so they never mix languages. `pe::LanguageRank` gives
the order: US English, another English, no language, then the file's own order. It chooses the
version resource among one per language, then the first string table in it that holds one of the
strings; the user's language plays no part. Spaces, tabs and line breaks around a string are left
out, and a string of them is none. The file version is the fixed `a.b.c.d`; without it, the `FileVersion` string of
that table.

Signer names and version strings are their author's choice and stay exact here, hidden characters
included. The code that shows one marks those (`VisibleText`, `common`).

## Packer sign

`PackedSign` is the first sign of a packer that `pe::FindPackedSign` finds in the first 64 KiB of the file
([rules](../pe/README.md#packed-images)): the rule and the section that matched. It is a sign
and no proof. A file that is no PE image has none.

## Enricher

One object serves the program: the entry point makes it and passes it to the services, so every
check shares its cache and threads. `Request` takes the file (`FileTarget`), the facts wanted, a
`RevocationMode` and a priority, and returns at once. `done` gets the facts on an I/O-pool thread,
with the file's identity (`FileFacts::file`). A check opens the file once and reads the identity, the
signature, the version, the headers and the identity again through that open. A request for no fact
gives the identity alone: a list compares it with the file its facts were read from.

| Rule | Behavior |
|---|---|
| One file, one check | Requests for one `FileTarget` and mode wait for one check. A check whose file another one is reading, under any name, joins it when that one gives every fact it wants. A normal check joins no lazy one, which background mode can hold up without end: the file is then read twice |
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

### The file of a request

`FileTarget` names the file in one of four ways:

| Target | Opened | Why |
|---|---|---|
| `path` alone | That path | Windows named it: a driver's NT path under `\\?\GLOBALROOT`, `\??\` as `\GLOBAL??\` |
| `process` | The image path read from the process (`FileSource::ImagePath`) just before the open, by the drive letters of the whole computer (`paths::GlobalDrivePath`), then bound by the lock below | A process can rename its running file and put another at the path a snapshot read |
| `process` with `base` | The NT path of the file mapped at `base` now (`FileSource::MappedPath`, `GetMappedFileNameW`), which must be the row's (`path`), then bound by the lock below | The same rename, of a DLL, and another file mapped at the base since the query. A search checks each file once, through the first row that maps it, then the next rows when that process is gone, then by the NT path alone |
| `path` with `stated` | Only where `native::OnLocalDrive` accepts it, at any priority; else `kNotChecked` | A process writes its loader list, and a path such as `\\?\pipe\x` or `\\?\GLOBALROOT\GLOBAL??\UNC\server\...` would make this program open a server or a pipe of its choice |

A process target's file is bound to the process by a lock (`detail::ProcessFileCheck`), in this
order:

1. The name is read from the process and the file opened at it, every share mode: the handle the
   check reads through.
2. The same path is opened again with read sharing alone (`FileSource::WhileLocked`): while that
   handle is open, nobody can rename, delete or write the file there.
3. Under it, the locked file must be the opened one, by identity and by its name on the volume, and
   the process must still name the path. Else `kChanged`. The name settles what the identity does not
   on FAT and exFAT, where a file ID is the place of a directory entry that another file can take.
4. The lock closes at once; the check goes on through the first handle, and a rename after that
   changes nothing.

The lock and its comparisons run in normal mode, also for a lazy check: while it is held, others
cannot rename the file. A sharing violation at step 2, from any handle that may write or delete the
file, is tried once more, then gives `kChanged`. A mapped data file (`FileTarget::data`) takes no
lock: its owner keeps writing it, and its content changes under any check. Only the name at its base
is compared with the row's.

A file on FAT or exFAT (`SourceFile::EntryPlaceIds`, also when it cannot be read) is read by each
check: never answered from the cache or another check, since a file moved into its directory entry
takes its identity. Its answer carries `FileFacts::entry_place_ids`, so a list never keeps its facts
across an identity check (`services::SameFile`).

Not covered by the lock:

- A file on a share: the server enforces the share mode and supplies the identity, the name and the
  bytes.
- The content of a file as it was when the process started: Process Herpaderping and Doppelganging
  change the file after the image section is made. The image comparison below finds that for a
  process's main image; a module is not compared.

### Image in memory

For a process's main image (`FileTarget::process` without `base`, or with `main_image`: the module
row `qi modules -s` gives it), the check that gives a signature also compares the image in memory
with the file the lock bound (`detail::CompareImage` through `SourceFile::CompareImage`). The images
are each `MEM_IMAGE` region of the file's name whose mapped file has the checked file's identity
(`detail::MappingsOf`), and, when none is at it, the base `PEB.ImageBaseAddress` names
(`FileSource::ProcessImage`, `PROCESS_VM_READ`). A region whose path `paths::OnShare` holds is never
opened: a process can map a file from a server of its choice. The mappings are taken in address order
up to 1 GiB together (`detail::kMostMappedBytes`), each counted as 1 MiB at least, and the first
whatever its size. When some are left out and none compared differs, a verdict that trusts the file
becomes `kPartlyCompared`. The check's `stop_token` ends the region
walk, the opens of the mapped files and the comparison, which looks at it before each mapping and each
1 MiB. Each image is compared in this order:

1. The headers, but `ImageBase`, which the loader sets. They hold no relocation.
2. A file with `IMAGE_FILE_RELOCS_STRIPPED` loaded at another base: a difference, since the loader
   cannot have put it there.
3. Every executable section that is not writable but `fothk` (below), with the file's base
   relocations applied for the base in memory (none without a relocation directory; the bytes of a
   type other than HIGHLOW and DIR64 left out), and then without the import address table, which the
   loader writes.

The base relocations are read, parsed and sorted once for a file (`detail::FileRelocations`, held by
the open file) at the first mapping at another base than the file's, and an error of theirs is that
of each such mapping. A value the table names several times is kept once, with the count, so a
mapping's comparison costs by its bytes and not by the table's size. `CompareImages` frees them when
it ends (`SourceFile::EndImages`): the signature check that follows can wait for a server.

An IL-only image under `il_only_as_loaded` (below) skips steps 1 and 2, gets no relocations and
keeps its import address table.

Any difference gives `kImageDiffers` in place of the signature's verdict, with where in
`Signature::image`. Once the process is open for `PROCESS_VM_READ`, a read of a mapping of the file
that fails is followed by a query of the region at that address (`native::QueryRegion`):

- An image region of the mapping's allocation base: a difference, with the page protection
  (`.text at RVA 0x1000 cannot be read (protection 0x101)`), such as a guard or no-access page set
  in code. On 26300 no process but a secure one had such a page (Observed, about 220 processes).
- Any other region: the mapping was unmapped after the region walk (`kErrorMappingUnmapped`). It is
  not compared and does not count as a mapping of the file.
- A failed query: its error, or `not read, the process has exited` when the process is ending.

A process that cannot be opened for it (a protected process, another user's), or that exited during
the read, keeps the signature's verdict with the reason in `Signature::image`. A live process in which
no region maps the file, or each was unmapped, and whose PEB base cannot be compared gives
`kImageDiffers` with `no mapping of the file`: it runs no image of its file. A read that was given up
(`workers::WasGivenUp`), of the PEB or of the image at its base, says nothing about the image: the
verdict stays, with that error as the reason. The comparison is made
for each process and given to that check's waiters; the file's facts are still shared and kept
except on FAT and exFAT, so two processes of one program wait for one signature check.

An exiting process loses its mappings, so a failed region walk, a walk that finds no mapping and a
failed region query each ask again, after the walk or the query, whether the process is ending
(`IsProcessDeleting`, `native::QueryProcessFlags`, or an exit time). An ending process reads `not
read, the process has exited`; a live one keeps the walk's or the query's answer. The signaled
handle and the exit code do not serve: "Terminating a Process" (Documented) lists them after the
removal of the process's code from memory. `IsProcessDeleting` or the exit time is set before the
address space goes (Observed on 26300: 98 processes exiting during a check, none read `no mapping of
the file`).

A secure (IUM) process, whose memory no other process can read, is not compared and its memory not
read: `secure process` beside the verdict. The kernel sets the flag (`IsSecureProcess`,
`native::QueryProcessFlags`) only for an image Windows runs as a trustlet, so a process cannot
claim it. When the flag cannot be read, the image is compared.

Not compared, so a process can run code its file does not hold and still read `verified`:

- Read-only sections that are not executable: the loader writes their delay-load tables and
  control-flow-guard pointers. An x86 image without `NX_COMPAT` can run code from them, since DEP is
  off for it under the default OptIn policy.
- Writable executable sections.
- `fothk`: Windows writes its function override thunks into it as it maps the image (measured on
  26100: `cmd.exe`, suspended before its first instruction). `CompareOptions::function_overrides_only`
  compares it and leaves out only the places the file's own function override entries name
  (`pe::FunctionOverrideRelocations`, read from the signed file, so a payload cannot widen them). It
  is off. On x64 every byte Windows wrote there lay in those places (Observed on 26300, 148
  processes); ARM64 is not measured.
- Code outside any image mapping of the file: private memory, or a mapping of another file.
- A change made after the check: the process runs its own code.
- Loaded modules: security products patch loaded DLLs in memory, so they need rules of their own.
- A secure (IUM) process (above).

The loader rewrites the optional header of an IL-only PE32 .NET image that a 64-bit process runs
(Community; `Magic` Observed on 26300):

| Field | In memory |
|---|---|
| `Magic` | 0x20B, PE32+ |
| `ImageBase`, the stack and heap sizes | 64-bit |
| Data directories and the section table | Moved by the wider optional header |

The loader applies neither base relocations nor imports to such an image (Observed on 26300, three
images at a moved base: the entry stub's one `HIGHLOW` value and the import address table read as in
the file). `CompareOptions::il_only_as_loaded` compares such an image without its headers, without
relocations and with its import address table. It is off until measured, so an AnyCPU .NET
Framework program can read `image in memory differs from its file (headers at RVA ...)`. It trusts
the magic in memory, which the process writes: before it is turned on, it must compare the header
fields the table does not list and the file's section table with the one memory holds at its moved
offset.

A debugger writes its breakpoints into the code it debugs, so a debugged process, `qi.exe` under a
coverage tool too, reads `image in memory differs`; so does an ASan build of QInternals, whose
runtime patches the statically linked CRT functions it intercepts. The product has no exemption: a
process can attach a debugger to itself, so one would turn the comparison off for any process. Only
the tests accept their own process's difference, under coverage and in the ASan build.

A process that has exited, or whose PID names another process, gives `kUnreadable`. Each open of a
file another process names sets `SECURITY_IDENTIFICATION` (`native::OpenFile`), so a pipe server behind
it can identify this program and not act as it.

### Threads and shutdown

Every check runs on a `qi-verify-<n>` thread (`Workers::DedicatedAbandonable`), a cache-only one too:
a signature check cannot be interrupted. Online, Windows gives each certificate chain 20 s and a
missing issuer 15 s more, the signer's and the time stamp's chain each, so a check can take 40 s or
more. A file of 383 MB took 1.1 to 1.9 s, and a slow disk takes longer. Either can pass the shutdown's
5 s join bound.

- At most 4 checks run at once. `qi modules -s -c` took 13.7 to 17.5 s for about 3,500 files on
  Windows build 26300. The Windows calls alone, measured outside the program on 3,472 files, took 10
  to 12 s on four threads and 31 to 47 s on one.
- An open of a file that another program holds an oplock on fails after about 250 ms with
  `ERROR_SHARING_VIOLATION` (`native::OpenFile`).
- At most 3 of the 4 are lazy, so a request the user makes finds a thread while servers that do not
  answer hold the lazy ones. At most 2 of the lazy ones check a signature, so a lazy read of a version
  or of the headers finds one too.
- Shutdown step 2 drops every waiting request. A check still running is left to end with the
  process, with the exit code unchanged ([workers
  README](../workers/README.md#abandonable-threads)).
- A `qi-verify` thread uses only what it shares, never the `LogSink`, and `Workers` only until step 2.

## Address names

`AddressNames::Resolve(addresses, stop)` blocks its caller, a worker, until each distinct address
has an `AddressName`. No other entry point exists.

| Outcome | When |
|---|---|
| `kNotLookedUp` | `snapshot::IsLookedUp` refuses the address: unspecified or loopback. No request |
| `kNamed`, `kNoName` | A lookup answered, now or in an earlier call. `kNoName` also for a failed lookup, and for an answer that is no host name: an address, or other characters than letters, digits, `-`, `_` and `.`. A public address takes ASCII only (`IsHostName`; a name in another script stays `xn--`), one of the own network letters and digits of any language (`IsOwnNetworkName`) |
| `kAbandoned` | No answer within `kNameWaitBound` (5 s) of the call; at once when an earlier call abandoned the address and its lookup still runs. Its queued lookup is dropped when no other call waits for it; a running one goes on, and its answer is kept |

- Answers are kept for the object's life, at most 8,192 addresses, the first kept leaving first.
  A failed lookup is kept too, so an address is looked up once per run.
- One lookup per address: a call joins the queued or running lookup of an address another call
  asked for.
- `kNameWaitBound` is set in that one place. On the test host, a lookup of an address with no
  name through `GetNameInfoW` takes 4.50 to 4.57 s (`WSAHOST_NOT_FOUND`), of which DNS answers in
  about 2 ms (Observed; the rest's cause unverified).
- `stop` ends the wait as the bound does: a canceled call drops the lookups queued for it alone.

### Lookup threads and shutdown

Every lookup runs `NameLookup::HostName` on a `qi-dns-<n>` thread (`Workers::DedicatedAbandonable`),
at most 4, which take the queued addresses in order. `NameLookupByNetwork` chooses the lookup by
`snapshot::IsOwnNetwork`:

| Address | Lookup | Who is asked | Ends |
|---|---|---|---|
| Own network | `OwnNetworkLookup`: `native::LookUpHostName` (`GetNameInfoW`), Winsock started for its life | The hosts file, DNS, then the address itself over NetBIOS (Documented by Microsoft's Windows SDK team) | Cannot be canceled; a server that does not answer can hold it past the join bound |
| Public | `DnsLookup`: `native::QueryDnsHostName` (`DnsQueryEx`) | The hosts file and DNS; never the address | Canceled after `kDnsQueryBound` (15 s) and by the thread's stop. A canceled query is a failed lookup, kept as `kNoName` |

- Shutdown step 2 drops every queued lookup and ends the idle threads. A `GetNameInfoW` still running
  is left to end with the process: INFO, no join-expiry WARN, exit code unchanged ([workers
  README](../workers/README.md#abandonable-threads)).
- A thread uses only what it shares: the queue, the cache and the waiting calls' answers, all by
  `shared_ptr`. It never uses `Workers` or the `LogSink`.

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
setting on, it opens the session there, hiding the setting from `dbghelp.dll`
([native](../native/docs/symbols.md#windows-kits-feedback-setting)), and the engine logs that at
INFO. With the setting off it returns `FeedbackOff`, and the start-up worker reads the setting again
before it opens the session: when it has been turned on meanwhile, symbols are unavailable with that
reason, since other threads run and it cannot be hidden. A setting turned on while the DLLs load is
not seen.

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
| Transport | `HttpsGet` ([native](../native/docs/symbols.md#https-get)): the system's proxy, no credentials, `https://` redirects only, the limits there |
| Check | The download goes to `qi-download-<pid>-<n>.partial` in the cache folder, created new, and is renamed by handle into the layout only once `pe::IsPdbFor` holds; otherwise it is deleted and the failure is `ERROR_INVALID_DATA`, logged at WARN. A PDB found in the cache is checked the same way before it is used; another PDB under its key is deleted and downloaded again |
| One at a time | One transfer per downloader; a request for a PDB a running or queued request is fetching, with the same config, joins it |
| Cancel | `Cancel(id)` answers that request at once; a transfer no other request waits for stops, and its partial file is deleted |
| Cache folder | A full drive path without `;` (`CheckCacheFolder`), opened as a `native::PrivateFolder` ([native](../native/docs/private-folders.md)): a missing one is created owner-only; an existing one keeps its security but is refused, with the reason, when another account owns it or can write in it. A chosen one (`SymbolServerConfig::chosen`) is refused too when another account can rename a folder above it, and a run as administrator creates a missing one only below a folder of the user (`native::CheckFolderOfUser`, `ERROR_CANNOT_MAKE`). In an existing chosen folder that is not the user's, a run as administrator gives what it adds that folder's security. Every folder and file below it is created and opened by handle, a junction or link refused at each level |
| Held for the lookup | `FetchedPdb::hold` keeps the cache folder, the two folders below it and the checked PDB open, the PDB shared for read only, until the lookup that opens it by path returns: the engine holds it across its `Find`, and Test passes it into its lookup's callback, so a stopped Test still holds it until the lookup ends |
| PDB in use | A PDB held open by a reader (DbgHelp, here or in another QInternals) is not replaced: the rename into place fails with `STATUS_ACCESS_DENIED` or `STATUS_SHARING_VIOLATION`, the downloader reads the cache again and uses the PDB there when it is the one asked for, otherwise fails with `ERROR_SHARING_VIOLATION` ("in use"). Any other rename failure is returned as it is. The partial file is deleted, the PDB in place left whole |
| Leftovers | `RemoveLeftovers` deletes `qi-download-<digits>-<digits>.partial` files not written for 2 minutes: a transfer writes at least once per receive limit, so a younger one can be another program's download. Other files are never leftovers |
| Clear | `ClearSymbolCache` deletes `<name>\<key>\<name>` files, the folders they leave empty and leftovers. It works through the handles of the cache and the folders in it. Other files stay, and so do a junction or link, which is not followed, and an empty folder another program has open |

No log line names the server or its host: Save Diagnostics bundles the log. `HttpsGet`'s errors name
the call and the status only; `SymbolService` adds the host for the dialog after it has logged.

### Download thread and shutdown

The transfer runs in the I/O-pool task `symbol download`. Shutdown step 2 stops its token, which
stops the transfer: the worker wakes, closes the request handle and returns once WinHTTP reports
the close, at most 4 s later ([native](../native/docs/symbols.md#https-get)), so step 3 joins the
thread within its bound (`TheShutdownEndsTheWaitForASilentServer`). The request waiting
then gets `ERROR_CANCELLED`; requests still queued are destroyed with the downloader, uncalled.
Destroy the downloader after the workers' shutdown and after the engine that uses it.

## Testing

`SymbolEngineTest`, `SymbolFeedbackTest` and `SymbolDownloaderTest` run on the shipped DLLs, copied
beside the test executable. No test here uses the network: the downloads go through a fake
transport, or to a loopback listener that never answers, and the address names through a fake
lookup. The online checks are
[`SignaturesOnlineTest`](../native/docs/testing.md) and `SymbolServerOnlineTest`.

| Test | Guards |
|---|---|
| `JudgeTest`, `CanKeepTest` | Each verdict from the codes, the last error and every chain error bit, and which are kept |
| `VersionFactsTest` | The language order among string tables and among version resources, strings of spaces, the fixed version before the string, the size of the reads of an 8 GiB file, files without a version |
| `FactsCacheTest`, `CheckQueueTest` | The bound, the two modes and the packer sign; the order of the checks, the two lazy limits, joining across files and priorities, and dropping |
| `EnricherTest`, `EnricherThreadTest` | Over fake files: a shared check, a replaced file, the mode rule, a network failure, a file written meanwhile, a share, a dropped request, a normal request and a version read beside held lazy checks, the packer sign read alone, background mode for the reads alone, no thread for a check or an answer; a stated path in each spelling of a server or a pipe; a request for no fact; a file of an unknown file system read by each request; in `enricher_process_test.cpp`, a process's image and a module's mapped file read anew, a swap between each step of the lock, a lock refused once and twice, two files of one identity told apart by name, the lock in normal mode, a data file without a lock, another file mapped at a base, an image that differs, one that cannot be read and one with no mapping of the file, a read given up, and a secure process not read, with one whose flag cannot be read compared |
| `EnricherShutdownTest` | A check held at the shutdown is left behind with no WARN, and its late return touches nothing; an answer refused as the shutdown begins is destroyed with no lock held; idle threads end |
| `SystemFilesTest` | Cache only: a system program signed in a catalog, the shipped `dbghelp.dll`, copies of it whose certificate table does not decode or is cut short, a copy of the program with a table that does not decode, an unsigned image; a running copy of `cmd.exe` renamed, with an unsigned file put at its path, checked as the process's image; a DLL this process maps checked at its base, then `kChanged` once renamed; a program that swaps its file with a signed copy in a loop while 40 checks run never gets the copy's verdict, swaps having happened; a file held by the lock cannot be renamed; this process's image matches its file, and a byte written into a suspended copy of `cmd.exe` is found; a suspended copy maps its image, and once terminated with its handle held, `ProcessImage` gives `memory: not read, the process has exited`; this process is not secure; more mappings of its file than are compared end with the entry that says so |
| `CompareImageTest` | Over a made-up image: a match at its own base and relocated, the import address table and `ImageBase` left out, a patched byte and an unrelocated pointer found, an image without relocations, the headers before a relocation directory past the file, the function override rule on and off, an IL-only image run as 64-bit under `il_only_as_loaded` compared without its headers, unrelocated and with its import address table; memory that cannot be read, a difference in a mapping of the file still there and an error at the PEB's base, after the process exited, for a mapping unmapped before the read, or when the region query fails; a read given up is an error, not a difference; a stop inside a section; the relocations read once for every image of a file, also when they do not parse, and a repeated one applied as often as it is named |
| `ProcessFileCheckTest` | Over fake files: the lock tried once more after a sharing violation and not after another error, the bound file by identity, name and path, a mapping that cannot be compared keeping the reason, an unmapped mapping alone and beside one that matches, the PEB base alone, a patched image, a process that cannot be opened, mappings gone and a region query failing as the process ends or while it lives, and the finding given to a waiter; a stop between two mappings, and mappings left out as a verdict in place of a trusting one only; an error of a compared mapping beside those left out; what a comparison keeps freed at each of its ends |
| `MappingsOfTest` | Over made-up regions: a mapping of the file kept by identity, another name or file left out, no region on a share or a pipe opened, the mappings past the limit on their bytes named as left out, nothing opened after a stop |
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
| `SymbolDownloaderTest` | Over a fake transport: the checked PDB kept owner-only and read from the cache after; no request without a server; another PDB, no PDB, a 404 and a failure leave nothing; Cancel and the shutdown during a transfer that never ends; a joined request and one transfer at a time; another PDB in the cache replaced; while the hold of a download, a cache hit or `Cached()` lives, the PDB refuses a rename and a delete and its folders a rename, and once it is released each renames; leftovers, a foreign `.partial` file kept, and Clear Cache. Through WinHTTP, to a listener that never answers: Cancel and the shutdown end the wait; an `http://` URL is refused. The engine fetches the PDB of a copy of the test program and reads the cache on the next lookup, also with a chosen cache that is not the user's, where all it adds has inherited entries; a request made while failures are answered waits (`ARequestMadeWhileFailuresAreAnsweredWaits`) |
| `SymbolServerOnlineTest` (`online`) | `ntdll.pdb` of this system's `ntdll.dll` from Microsoft's server, checked, kept, and named in a lookup |
| `AddressNamesTest` | Over a fake lookup: answers kept for the run, a failed lookup and a loopback address, at most 4 lookups at once, the bound abandoning an address whose answer is kept when it comes, a canceled call dropping its queued lookups (a later address takes the freed thread), and a shutdown with a blocked lookup leaving `qi-dns-1` behind with no WARN, and one that can be canceled leaving no thread |
| `HostNameTest` | The characters of a name, and an address in the digits of any language refused |
| `NameLookupByNetworkTest` | Own-network addresses go to one lookup; public ones, 100.64.0.0/10 included, to the other |
| `HandlesAndModulesReturnToTheirStart` | After the engine is destroyed: no symbol DLL loaded without a lookup, `msdia140.dll` alone after one; after two engines with a lookup, the handle count is unchanged after each of four more and the module count after all |
