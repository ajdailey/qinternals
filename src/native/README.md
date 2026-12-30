# native

The native-access library: owner types for Windows resources, scoped token state, elevation,
the Windows build, the string table reader, thread and console control calls, stack capture,
and the probes and layout tables for the undocumented Windows interfaces QInternals uses. It is
the only library that includes NT headers, resolves exports at run time or uses
`reinterpret_cast`; Semgrep rules `nt-headers-in-native`,
`nt-calls-in-native`, `dynamic-loading-in-native` and `reinterpret-cast-in-native` fail those
anywhere else, except that the last two also allow the undocumented UI interfaces in
[`src/ui_native`](../ui_native/README.md). `process-opens-in-native` and `network-in-native` fail a
process or thread open, a handle copy and network code outside `src/native/src`, tests exempt.

## Public interface

Headers under `include/qi/native/` use QInternals and standard C++ types only (Semgrep rule
`public-headers-qinternals-types`). A failure the caller handles is a `qi::Result<T>` carrying the
Win32 error or NTSTATUS and the call that returned it. Three calls report less: `WriteStandard`
returns false, `QueryDriveDevices` leaves out a letter whose query fails, and `LocalTimeNow` returns
zeros.

| Header | Purpose and caller requirement |
|---|---|
| `elevation.h`, `windows_build.h`, `system_info.h` | Elevation, build, edition, architecture, app mode, local time, environment and executable path. `FolderOf` keeps a volume root's separator |
| `scoped_privilege.h`, `scoped_impersonation.h` | Token state ([below](#scoped-token-state)) |
| `etw_owners.h` | ETW session and trace owners ([below](#owner-types)) |
| `etw_calls.h` | ETW controller and consumer calls, and an event's TDH schema ([below](#etw-calls)) |
| `etw_filter_events.h` | The minifilter callback events of a system-logger session ([docs/etw.md](docs/etw.md)) |
| `performance_clock.h` | The performance counter, its frequency and the system time at one moment |
| `probes.h` | The probe report ([below](#probes)); run it on a worker |
| `string_table.h` | Resource strings without `LoadStringW`: `qi.exe` cannot import user32 |
| `threads.h` | Thread names, listing, start modules, priority, waits and termination, kernel events. Only `src/workers` starts threads |
| `stack_capture.h` | Another thread's stack ([below](#stack-capture)) |
| `console_control.h` | Console control events; the handler's destructor waits for running handler calls |
| `console_output.h` | Text to a console, or UTF-8 to a file or pipe ([below](#standard-streams)) |
| `character_kind.h` | Whether a character is a letter, a mark or a digit of any script (`icu.dll`, loaded on first use) |
| `text.h` | UTF-8 conversion, strict or with U+FFFD for invalid input, ordinal comparison without case, and the invariant upper-case table of every UTF-16 code unit |
| `processes.h` | Process list, system counters, `ProcessHandle` and `QueryNtImagePath`, the NT path of the file the kernel created a process from. `AccountNameOfSid` can block on a domain controller |
| `process_command_line.h` | A running process's command line, through a `ProcessHandle` |
| `modules.h` | A process's loader lists, image and mapped-view regions and image flags, and the kernel drivers ([below](#reading-another-process)). Each blocks: call it from a worker. A load reason is a `LoadReason` (`values.h`), mapped from the system's value; a value outside 0 to 9 is `kUnknown` |
| `handles.h` | The system handle table, the object types, `DuplicatedHandle` (another process's handle, opened with `ProcessAccess::kDuplicateHandles`), `ObjectNameQuery` and `DeviceNameQuery` (no allocation or lock in `Run`, for the terminable worker; block on pending synchronous I/O), key names, and the targets of process, thread and token handles |
| `symbols.h` | The symbol DLLs of a folder, the name of an address, and the address of an export of this process ([below](#symbol-session)) |
| `https_get.h` | `HttpsGet`, the symbol downloads' GET ([below](#https-get)) |
| `private_folder.h` | `PrivateFolder` and `PrivateFile`, the symbol cache's folder and files ([below](#private-folders)) |
| `kits_feedback.h` | The Windows Kits feedback setting ([below](#windows-kits-feedback-setting)) |
| `loader_rules.h` | Where the process loads DLLs from ([below](#loader-rules)); called first in each entry point |
| `services.h` | The active Win32 services this process may query, with their processes |
| `restart_event.h` | The wait for an elevated instance ([below](#restart-event)) |
| `values.h` | The value types the queries return, with no query: the one native header the model libraries include |
| `devices.h` | Drive devices, volume devices with their drive types, the Windows directory, the user SID and file identity; used by [`src/paths`](../paths/README.md) |
| `open_file.h` | `OpenFile`: one open of a file that others can still write, replace and delete, or only read (`Sharing::kRead`), for its bytes, its identity, its name on the volume and its signature |
| `process_image.h` | A process's main image base (`PEB.ImageBaseAddress`), reads of its memory, the region at an address (`VirtualQueryEx`) and its secure and ending flags (`QueryProcessFlags`), for the image comparison. `QueryProcessFlags` fails on a short reply or one whose process ID is not the handle's |
| `signatures.h` | What Windows reports of a file's signature ([below](#signatures)) |
| `compression.h` | `Compressor` and `Decompressor`: XPRESS with Huffman coding through the Compression API's buffer mode (a load-time `cabinet` import, documented since Windows 8, no probe). `Decompress` writes into a buffer of the size the caller expects and refuses any other. Damaged input can give other bytes without an error: compare a hash first |
| `sha256.h` | `DigestOf`: the SHA-256 of bytes in memory |
| `known_folder.h` | The user's local application data folder and profile folder ([below](#files-and-folders)) |
| `run_user.h` | `RunUser`, `ProcessRunUser`, `CheckFolderOfUser`: where a run as administrator may create a folder ([below](#files-and-folders)) |
| `files.h`, `folders.h`, `replacing_file.h` | File and folder access, with the links its opens refuse ([below](#files-and-folders)) |
| `endpoints.h` | The TCP and UDP endpoint tables, owner modules, the `Winsock` owner and the name lookups ([below](#endpoint-tables)) |
| `system_totals.h` | The physical disks' performance counters and the network interfaces' octet counters ([below](#system-totals)) |

## Stack capture

`MakeStackCapture` returns the `StackCapture` for this process. A caller reports the `Result` it
gets, frames or error, and never checks which implementation it holds.

| Implementation | Chosen for | `Capture`, `CaptureById` |
|---|---|---|
| `StackWalker` | An ARM64 build; an x64 build on an x64 host or after a failed probe | The frames, read with no allocation or lock while the thread is suspended ([workers README](../workers/README.md#survivor-stacks)) |
| `UnavailableStackCapture` | An x64 build on an ARM64 host | `ERROR_NOT_SUPPORTED` with the operation "stack capture unavailable under emulation; use the ARM64 build". Suspends nothing; the error allocates |

The probe reads the host machine once per process with `IsWow64Process2` (`QueryOsMachine`): x64
emulation is not WOW64, so the native machine is the only part that differs (Documented, "How
emulation works on Arm"). `Workers` runs the probe at construction and logs a failure at WARN.
Under x64 emulation the walk stops after two ntdll frames, and capturing a thread that held the
heap lock hung the test process (both Observed on the hosted `windows-11-arm` runner; cause of
the short walk assumed: the x64 unwind cannot walk the ARM64X ntdll; the hang not analyzed).

## Symbol session

`SymbolSession::Open(folder)` loads `msdia140.dll` and `dbghelp.dll` from `folder`, the program's
own, and opens a DbgHelp session. `msdia140.dll` reads the PDBs: without it `dbghelp.dll` names
nothing from a PDB (measured on 26300). Nothing links `dbghelp.lib`: the functions are resolved from
the loaded module. [`enrich`](../enrich/README.md) owns the one session and runs its calls one at a
time.

`symsrv.dll` is neither shipped nor loaded: no search path names a symbol server, and
`SYMOPT_DISABLE_SYMSRV_AUTODETECT` keeps a folder in store layout a plain folder. A session and a
lookup run without it (`ASessionAndALookupNeedNoSymSrv`).

Each DLL is the pinned one or does not load. `PinnedFile` opens the file with read sharing only,
hashes it through that handle, compares the SHA-256 compiled in from
`third_party/symbol_dlls/pins.txt` and keeps the handle until the load has returned, so the file
cannot be replaced in between. The folder is held against rename and delete only: files can still be
added to it. A DLL that is a link is refused, told by the handle's final path; a OneDrive or
deduplicated file is read in place (not verified). This covers a portable copy in a folder the user
can write to, whose programs could otherwise plant a DLL for the next elevated start.

`Find` searches the image's folder for the PDB, then the PDB folder it is given: the symbol cache's
folder of that PDB ([enrich](../enrich/README.md#symbol-server)). It ignores the PDB path the image
records (`SYMOPT_IGNORE_CVREC`), which can name a share, `_NT_SYMBOL_PATH`, and symbol stores found by
folder layout, and shows no dialog. It refuses an image on a network drive or share, and an image
folder or PDB folder whose name holds `;`, which separates search paths. Only the drive is checked: a folder link
on a local drive that leads to a share passes. A lookup cannot be interrupted. After the first one
`msdia140.dll` stays loaded until the process ends, also when the session is closed: `dbghelp.dll`
keeps a reference to it (measured).

### Windows Kits feedback setting

`dbghelp.dll` reads the machine's opt-in to the Windows Kits feedback program: `OptIn` under
`HKLM\SOFTWARE\Microsoft\Windows Kits\Ceip`, then under the `Wow6432Node` copy. QInternals has no
telemetry, so it keeps the setting from the DLL. It changes no registry value.

| `QueryKitsFeedback` | `SymbolSession::Open` |
|---|---|
| `kOff`: each key or its value is absent, or a `REG_DWORD` of 0 | Nothing to hide |
| `kOn`: anything else, a failed read included | `LocalMachineRedirect` covers the `SymInitializeW` call. When it cannot be set, `Open` fails; it never initializes without it |

`LocalMachineRedirect` makes `HKEY_LOCAL_MACHINE` name `HKLM\HARDWARE`, which has no `SOFTWARE` key
(`RegOverridePredefKey`), and restores it when it is destroyed. A failed restore ends the process
with exit code 72 and a line on stderr and the debugger output; the GUI program's user sees it end
only.

The redirect is process-wide: meanwhile an `HKLM` open on any thread fails. So with the setting on,
the caller opens the session before it starts a thread
([enrich](../enrich/README.md#symbol-engine)). The DLL loads are left out.

Measured on 26300 with these DLL versions: the setting is read in the first `SymInitializeW` after
`dbghelp.dll` is loaded and at no other step tried, that call opens no other `HKLM` key, and with
`HKLM` redirected to an empty private key, for 0.9 to 2.7 ms, no read reached the real keys. Not
measured: the programs themselves, whose redirect goes to `HKLM\HARDWARE`, and a machine where the
setting is 1.

### Loader rules

`ApplyLoaderRules` is the first call of both programs, before any thread starts. It changes the
whole process for good, shell extensions included:

| Rule | Effect |
|---|---|
| `SetDefaultDllDirectories` | A DLL loaded by name comes from System32 or an `AddDllDirectory` folder, not the program's folder, the current folder or `PATH`. `dbghelp.dll` loads `srcsrv.dll` and `symaudit.dll` by name; neither ships |
| Every `DBGHELP_*` variable removed | An elevated process starts with variables the user's programs can set, and `dbghelp.dll` takes paths and behavior from them |

The pinned DLLs hold the names `DBGHELP_ASSERT_BREAK`, `DBGHELP_DBGOUT`, `DBGHELP_DIA_ISTREAM`,
`DBGHELP_DIA_PATH`, `DBGHELP_DISABLEACCESSTIMEUPDATE`, `DBGHELP_HOMEDIR`, `DBGHELP_LOG`,
`DBGHELP_SERVICE`, `DBGHELP_TOKEN`, `DBGHELP_WINHTTP` and `DBGHELP_WININET`. The rule removes by
prefix, so a name a later version adds goes too. The DLLs also hold names of `SYMSRV_*` and `_NT_*`
variables, which stay set, in an elevated run too. They concern symbol search paths and the symbol
server. `Find` sets its own search path, no `symsrv.dll` is loaded, and the downloader reads none of
them.

`EntryPointTest` ([startup](../startup/README.md#testing)) fails when a program's entry point does
not start with the call, or its image lacks the link flag below.

`/DEPENDENTLOADFLAG:0x800` (`qi_add_executable`) gives the programs' static imports the same limit:
System32 only. Sanitizer builds leave it out, since their runtime DLL is found on `PATH`.

## HTTPS GET

`HttpsGet` makes one WinHTTP GET in asynchronous mode and waits for it on the calling thread, for
the symbol downloader:

| Rule | Behavior |
|---|---|
| Scheme | `https://` only; anything else is `ERROR_INVALID_PARAMETER` before a connection |
| Proxy | The system's (`WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY`); no environment variable is read |
| Credentials | None: autologon policy high, WinHTTP's authentication and cookies off. A 401 or 407 is `ERROR_ACCESS_DENIED` naming the status |
| Redirects | Followed to `https://` only (`WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP`), at most 5; a refused one is `ERROR_BAD_NET_RESP` with its status, one past the limit `ERROR_WINHTTP_REDIRECT_FAILED` |
| Limits | `HttpsLimits`: name resolution and each connection 15 s, each wait for the server 30 s, the body 2 GiB (the stated length and the bytes read) |
| Headers | The user agent the caller gives; WinHTTP adds `Host` and `Connection` |
| Errors | Name the call and the HTTP status, never the host: the log goes into the diagnostics bundle |
| Cancel | The send, the wait for the reply and each read wait on a condition variable with the stop token. A stop wakes the worker, which returns `ERROR_CANCELLED` and closes the request handle |

Only the worker closes a handle, so no handle value is used after its close, and the stop callback,
which runs on the thread that requests the stop (the UI thread for Stop), calls no WinHTTP function.
WinHTTP's status callback writes the request's state under a lock; after the close the worker waits
for `WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING` before it frees that state, at most 4 s, past which it
leaves the state allocated rather than free it under a callback still to come; 4 s keeps a close at
shutdown step 2 inside step 3's 5 s join bound.

## Private folders

`PrivateFolder` (`private_folder.h`) holds a folder whose owner is a trusted account (this process's
user, SYSTEM, the Administrators group, TrustedInstaller) and whose DACL lets no other account
write, create, delete or change its security (`CheckNoOtherWriter`: allow entries only, entries for
children only passed over). A missing folder is created owner-only. With `Ancestors::kChecked`, each
folder above it up to the drive root must have a trusted owner and let no other account delete it,
delete what it holds or change its security (`CheckNoOtherRenamer`), since such an account could
rename the folder away and put another in its place; `DELETE` on the drive root itself is not
counted, as a root cannot be renamed. The check runs before anything is made, and a missing parent
is then made owner-only, so a refusal leaves no folder behind. With `Ancestors::kTrusted` a missing
parent takes the security of the folder above it. Either way it is made through the handle of that
folder, which must exist and be no junction.

With `Ancestors::kChecked`, `CheckFolderOfUser` (`run_user.h`) decides on that same handle whether the
run may make the missing folder or two: with administrator rights, or when these cannot be read, only
below a folder in the user's profile or owned by the user. Otherwise `Open` fails with
`ERROR_CANNOT_MAKE` and makes nothing.

`Open` asks `CheckFolderOfUser` once more, on the opened folder itself under `Ancestors::kChecked`. The
answer stays with the `PrivateFolder` and every `Child` of it, and decides the security of each new
folder and file:

| Folder | New folders and files |
|---|---|
| Passes: the user's, or any in a run without administrator rights | Owner-only |
| Does not pass, such as a shared cache in a run as administrator | The entries of the folder they are made in, and the Administrators group as owner, since an owner can change the access list. Where that folder has no entries for children: full access for Administrators and SYSTEM. `ERROR_ACCESS_DENIED`, and nothing made, when the entries let another account write (`CheckNoOtherHeir`) |

A subfolder that is there keeps its access list, and what is made in it takes that subfolder's
entries. `MoveInto` leaves a file the entries it was made with.

Below a private folder nothing is resolved by path:

| Call | Does |
|---|---|
| `Child` | Opens or creates a subfolder with `NtCreateFile` relative to the folder's handle (`FILE_OPEN_REPARSE_POINT`); a junction or link is refused, and the subfolder is checked as the folder was. A new one gets the security above |
| `NewFile` | A new file (`FILE_CREATE`) with the security above: a name taken fails, never appends |
| `ExistingFile` | A file for reading, shared for read only, so nobody writes, renames, replaces or deletes it while it is open; a link, a second hard link or a file another account can write is refused |
| `RemoveFile` | Deletes by handle (`FileDispositionInfo`); a link goes itself |
| `PrivateFile::MoveInto` | Renames by handle into another `PrivateFolder`: `NtSetInformationFile` with `FileRenameInformation` and the folder as its root directory. `SetFileInformationByHandle` cannot do it: it makes a relative name a full path first, and a full path beside a root directory is `ERROR_INVALID_PARAMETER`. A target held open fails the rename and stays as it was |

The symbol cache uses it: an elevated QInternals must not create, replace or read a file in a
folder another account controls, as a cache folder such as `C:\Symbols` inherits Authenticated Users
Modify from the root of the drive. A cache chosen in Options > Symbols is opened with
`Ancestors::kChecked`. Two caches are not checked above: the default one, under the user's profile,
and the portable one beside the executable, whose folder an account must not control anyway, since
it could replace `dbghelp.dll`. A swap of a folder above while a lookup reads the PDB is then left
to the held handles. One level of that is measured: `FoldersTest.AHeldFolderAndItsParentCannotBeRenamed`
asserts that the parent of a held folder cannot be renamed; the grandparent and above are not
measured.

In a shared cache whose read entry for users covers that folder alone, a file that an elevated run
adds cannot be read by the same user's later unelevated run: access denied.

## Files and folders

Files and folders refuse only name-surrogate reparse tags (junction, symbolic link, mount point),
the rule in `IsLinkReparseTag`. Another tag, such as a OneDrive placeholder, is used in place (not
verified on a OneDrive folder).

- A call that takes a `HeldDirectory` and a name opens, creates, renames or deletes that name relative
  to the folder's handle (`NtCreateFile`, `NtSetInformationFile`). No path is resolved, so a folder
  that was renamed, replaced or made a mount point after it was opened leads nowhere else. A name with
  a separator or a colon is `ERROR_INVALID_NAME`. Use these calls for every file in the settings and
  log folders; a held folder does not make a path below it safe.
- An open does not wait for a program that holds an opportunistic lock and does not give it back: it
  is tried 10 times 25 ms apart (`FILE_COMPLETE_IF_OPLOCKED`), then fails with
  `ERROR_SHARING_VIOLATION`. A lock taken between the look at a rename's target and the rename can
  still hold the rename.
- `ListDirectory` lists a held folder through its handle. `RemoveEmptyFolder` deletes an empty folder
  in a held one and refuses a junction or link. It opens the folder without sharing, so a folder
  another program has open stays, and a lock on it does not hold the call.
- `AppendFile` opens with append access and no write sharing. It and the reads refuse a symbolic
  link or a second hard link.
- `ReplacingFile` writes a temporary file in parts, flushes it and renames it to the target; the
  rename is tried 10 times 25 ms apart on a sharing violation or access denied. `Commit` fails with
  `ERROR_SHARING_VIOLATION` when another program has the target open or mapped as an image, and with
  `ERROR_ACCESS_DENIED` when the user may not replace it. A handle for the attributes alone and a
  mapped image take no part in the share check, so only the rename finds them: when it is denied
  although the target, a writable file, opened with `DELETE` access, the target is in use. Whether a
  mapped data view denies the rename is not tested; a denial has the same error. It flushes every
  16 MiB, so the last flush is short, and `Commit` looks at its stop token after that flush and
  before each try.
- `ReplacingFile` holds the target's folder from `Create` to its end, and creates, renames and deletes
  the temporary file through handles. A folder that this user may add files to but not list is held with
  `FILE_ADD_FILE` instead of `FILE_LIST_DIRECTORY`. A path to a device is `ERROR_INVALID_NAME`, and so is any
  other `\\.\` path without a drive letter: a volume is named `\\?\Volume{<GUID>}\`. The
  file, `<name>.<8 random hexadecimal digits>.tmp`, is created
  new and shared with nobody; a name that is taken is left alone and another is drawn. It is deleted
  when the object goes without a commit; a process ended first leaves it. A file that stays is one
  WARN with its name in `ReplacingOptions::log`, or in the log given to `Discard`. `WriteFileReplacing` is one write of it, without a log.
- `Readers::kUserAndAdministrators` gives the file, from its creation, an access list of its own: this
  user, the Administrators group and SYSTEM. When every allow entry of the file it replaces is for one
  of these and the user's own entries allow reading, the file gets that list instead, which admits the
  same accounts or fewer. A list with an entry that denies reading is not taken over. A volume without
  access lists takes the file without one. With a list on a server the entry `OWNER RIGHTS` is added,
  since the server can know the user under another SID (assumed, not run).
- `ReplacingFile::CommitOrKeep` keeps a file whose target cannot be replaced: it renames the file to
  the first free name of `<name> (2)<extension>` to `(999)`, never over an existing file, and returns
  the path. When each name is taken, or one is refused with `ERROR_ACCESS_DENIED`, the file stays
  under its temporary name (`PlacedFile::held`). When that move fails for another reason, such as a full
  disk, it deletes the file and returns the replace's error.
- After `Commit`'s tries, `CommitOrKeep` makes a move to the target's own name that replaces nothing,
  because the replace fails alike when the temporary file is the one in use, for example by a virus
  scanner. Each move has `Commit`'s tries, but on `ERROR_SHARING_VIOLATION` a move that replaces
  nothing goes on, every 25 ms, until 5 s after the first move. A stop ends each wait
  (`ERROR_CANCELLED`) and deletes the file.

| That move | Then |
|---|---|
| Succeeds: the target is gone | The file has the target's name |
| `ERROR_SHARING_VIOLATION` until the 5 s end: the temporary file is held | It stays, complete, under its temporary name, which is returned with `PlacedFile::held`. The same when a free name finds it held |
| `ERROR_ALREADY_EXISTS`: the temporary file is free, the target stands | The replace again, then the free names |
| `ERROR_ACCESS_DENIED` | The free names |

- `ReplacingFile::Space` gives the free and total bytes of the target's volume, within the user's
  quota.
- `ReplacingFile::CheckTarget` finds a target that is read-only or that another program has open to
  read, write or delete it, with the same tries as the rename. It opens the target without sharing: `MoveFileExW` fails with
  `ERROR_ACCESS_DENIED` beside a reader that shares delete access too (measured on 26300, NTFS). A
  program that opens the target after the check still makes the replace fail.
- `HeldDirectory` holds a folder open without delete sharing. `Open` does not follow a reparse point
  and checks the final path; `FinalPath::kFollow` follows a junction, for the executable's own
  folder. `CreateOwnerOnly` creates the folder owner-only, owned by the token's user, with the DACL
  set on the held handle. The set changes the folder alone, never what it holds or a link in it
  names. `OpenIn` opens a folder in a held one, creating it if asked. `CreateOwnerOnly` refuses an existing folder of another owner than that user, SYSTEM or
  the Administrators group.

While held, the folder and the folders above it refuse rename and delete. A process of the same user
can still make an empty held folder a mount point, so names in it are used through its handle only.

`LocalAppDataFolder` reads the user's local application data folder from Windows
(`SHGetKnownFolderPath`, loaded from System32 at the call), not from `%LOCALAPPDATA%`. The user's own
registry can move that folder. `UserProfileFolder` (`GetUserProfileDirectoryW`, loaded alike) comes
from the computer's list of profiles, which only an administrator can change.
`HeldDirectory::BelongsToUser` reads the owner of a held folder through its handle; a group is never
the user.

`CheckFolderOfUser(folder, user)` decides whether the run may create something in a held folder whose
path the user's settings or registry chose. `RunUser` gives its facts, `ProcessRunUser` those of the
process:

| Run | Passes |
|---|---|
| Without administrator rights | Every folder, unasked |
| With them, or when the elevation cannot be read | A folder in the profile folder, or one the user owns. A fact that cannot be read counts against the folder (`kFolderNotOfUser`) |

`OnLocalDrive` accepts `X:\...`, with or without `\\?\`, and `\\?\Volume{...}\...`, on a root
`GetDriveTypeW` calls fixed, removable, CD-ROM or RAM disk. Every other form is refused unread: Windows reaches a
server or a pipe through many spellings (`\/server`, `\\?\GLOBALROOT\GLOBAL??\UNC\...`,
`\\?\pipe\...`). `OpenFile::Sharing::kRead` opens a file that others may read alone, so nobody renames, writes or deletes
it while the handle is open. `OpenFile` and `QueryFileIdentity`, which open files other processes name, set
`SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION`: a pipe server behind such a name can identify
this program and not act as it.

`QueryFileIdentity` and `OpenFile::Identity` read the volume serial and file ID from `FileIdInfo`.
FAT32 fails it with `ERROR_INVALID_PARAMETER` (Observed on 26100). On that error, and only on a
volume whose file system `GetVolumeInformationByHandleW` names FAT, FAT32 or exFAT, they read
`GetFileInformationByHandle`: the 32-bit serial, and the 64-bit file index in the low 8 bytes of the
ID. Any other volume failing `FileIdInfo`, such as a share whose server lacks it, gives that error,
as does a failed file system read: a server's file index need not be unique. Every index-form
identity is on a volume `OpenFile::EntryPlaceIds` marks.

`IsAtOrUnder` and `PathIsAtOrUnder` compare final paths by whole components, with no answer for a
DOS name against a volume GUID name. Final paths compare in one form: `\\?\` dropped, `\\?\UNC\` as
`\\`, `\\?\Volume{guid}\` kept for a volume without a drive letter.

## Standard streams

`WriteStandardLine` writes a line that can hold text QInternals did not choose:

| `LineKind` | Console | File or pipe |
|---|---|---|
| `kText` | Hidden characters as marks (`VisibleText`, `common`) | The same |
| `kCsv` | The same | Exact |

`WriteStandard` writes its text as given, for a line that is already clean. An unpaired surrogate
becomes U+FFFD in a file or pipe: a file name can hold one, and it must not end the output.

## Signatures

`ReadSignature` runs `WinVerifyTrust` on an `OpenFile`: the signature in the file first, then, when
the table below says so, the one a catalog holds for the file's hash. Every call reads through the
one handle. It shows no window, and closes the trust state on every path. A certificate signed over
an MD2 or MD4 hash is refused (`WTD_DISABLE_MD2_MD4`).

- The caller says whether the file has signature data (`SignatureData`): `native` does not parse PE
  headers.
- The result of the file's own signature decides whether the catalogs are searched:

  | The file's own signature | Catalogs |
  |---|---|
  | None | Searched: any catalog that lists the file decides |
  | Signature data that does not decode | Searched: only a catalog that verifies (code 0) replaces the file's result, and a failed search leaves it. A catalog's hash leaves that data out |
  | `kTrustUntrustedRoot` or `kTrustIncompleteChain`, no chain with a revoked or distrusted certificate | Searched, with the same rule. A DLL of a Windows system app has a signature under a root the system does not trust, and a good catalog |
  | Anything else: good, revoked, distrusted, expired, a changed file, a damaged value | Not searched |

- A search finds only the catalogs that list their files by its hash: SHA-256 first, then SHA-1, which
  older driver packages use. A search that finds no catalog therefore hashes the
  file twice.
- Of several catalogs the first that verifies decides, else the first whose signature names a signer.
- A certificate chain must end in a root the machine trusts. Windows also accepts the roots of the
  current user, a store any program of the user can write, so `AddChain` (`signature_chain.h`) asks
  the machine's chain engine (`HCCE_LOCAL_MACHINE`) for the root of each chain, the time stamp's too. A
  root it does not trust sets `kChainUntrustedRoot`, and `kTrustUntrustedRoot` in place of code 0. The
  roots of a domain's policy and of an enterprise are in the machine's stores and stay trusted.
- `RootErrors` judges that root at the time `WinVerifyTrust` checked the signer (`sftVerifyAsOf`).
  Windows distrusts some expired roots from a date on, and a file stamped before it stays valid. No
  time makes a root trusted that is not in the machine's stores.
- For a file without a signature, a catalog search that does not reach its end fails the call, unless
  it has found a signer.

`SignatureFacts` gives no verdict; [`enrich`](../enrich/README.md#signature-verdicts) does. A caller
must not read the code alone:

| Code | Also read |
|---|---|
| 0 | `revocation_known` and `chain_errors`, from the chains of the signer and of the time stamp: Windows returns 0 also when it has no revocation data (measured on 26300) |
| `kTrustNoSignature` | `has_signer`: a signature with a damaged value has this code and a signer, an unsigned file none (measured on 26300). `undecoded`: the file has signature data and no signer could be read. `last_error`: a code other than Windows' three for no signature (`SaysNoSignature`) and those for bytes that do not decode (`SaysUndecodable`) is a failure to read |
| `kCryptBadMessage` | The signature's first bytes are overwritten (measured on 20348 and 26100). One cut short gives `kTrustNoSignature` and no signer |

The mode decides what goes to the network:

| `RevocationMode` | Network |
|---|---|
| `kOnline` | Windows asks the servers the certificates name for revocation data, and downloads an issuer certificate the signature lacks. It can also download an update of the trusted roots from Microsoft |
| `kCacheOnly` | No request (`WTD_CACHE_ONLY_URL_RETRIEVAL`; measured on 26300) |

The call cannot be interrupted. Online it can wait 40 s or more for servers that do not answer, so
it runs on an abandonable thread. The process can end during it. Each check asks for a catalog
context of its own, which takes about 0.1 ms.

## Endpoint tables

`ReadEndpointTable` reads one of four tables: `GetExtendedTcpTable` with `TCP_TABLE_OWNER_MODULE_ALL`
or `GetExtendedUdpTable` with `UDP_TABLE_OWNER_MODULE`, for IPv4 or IPv6. These calls, the owner
lookups, `GetNameInfoW` and `DnsQueryEx` are documented: static imports, no probe.

- The buffer is a `std::vector<std::byte>`, whose allocation meets the rows' alignment
  (`static_assert`). On `ERROR_INSUFFICIENT_BUFFER` it grows to the size the call reports plus an
  eighth, since the table can grow before the next call, up to 64 MiB. `EndpointTable::calls`
  counts the calls.
- The decoders (`src/endpoint_decoders.h`) copy each row out of the reply; a reply shorter than its
  header, or whose row count passes its end, fails with `ERROR_INVALID_DATA`.
- `ReadOwnerModule` rebuilds the row with its `OwningModuleInfo` and calls `GetOwnerModuleFrom*Entry`
  (`TCPIP_OWNER_MODULE_INFO_BASIC`). The two names must end inside the buffer.
- `LookUpHostName` (`NI_NAMEREQD`) cannot be canceled and can send a NetBIOS request to the address
  itself, so callers use it for own-network addresses only. `PortServiceName` passes no host buffer,
  so it reads the local services database only (assumed: not measured). Both need a started
  `Winsock`.
- `QueryDnsHostName` sends one PTR query through `DnsQueryEx` and waits for its callback, a bound or a
  stop token. After `DnsCancelQuery` it still waits for the callback, since the query writes to the
  caller's frame until then. Its options:

| Option | Effect |
|---|---|
| `DNS_QUERY_NO_NETBT` | No NetBIOS (Documented) |
| `DNS_QUERY_NO_MULTICAST` | No LLMNR or mDNS (assumed from the name: Microsoft lists the value without a description) |
| `DNS_QUERY_TREAT_AS_FQDN` | No DNS suffix of this computer is added (Documented) |
| `DNS_QUERY_DISABLE_IDN_ENCODING` | An `xn--` name is treated as ASCII (Documented); that the answer keeps it is not measured |
| `DNS_QUERY_NO_HOSTS_FILE` not set | The hosts file is read (Documented); that its entries answer a PTR query is not measured |

## System totals

`system_totals.h` reads the inputs of the Processes tab's Disk and Network totals through documented
calls, with no elevation and no probe (`cfgmgr32` and `iphlpapi` imports).

- `DiskCounters` keeps the list of present `GUID_DEVINTERFACE_DISK` interfaces, not handles, so a
  removable disk can be ejected between reads. It lists them on the first `Read` and once
  `kDiskRelist` (10 s) has passed, so an added or removed disk shows. Each `Read` opens each listed
  disk with access 0 and `FILE_SHARE_READ | FILE_SHARE_WRITE`, sends `IOCTL_DISK_PERFORMANCE` and
  closes it, returning `IdleTime` and `QueryTime` with the interface path as the disk's identity.
  A disk that fails to open or read is left out of that read and does not start a listing; only a
  failed listing is an error.
- `WindowsDiskDevices` is the listing and per-disk read behind the `DiskDevices` seam
  (`CM_Get_Device_Interface_ListW`, its buffer grown on `CR_BUFFER_SMALL`, a failure reported as the
  Win32 code `CM_MapCrToWin32Err` gives with the `CONFIGRET` in the text). `DiskCountersTest` runs
  `DiskCounters` over a scripted one.
- `ReadAdapters` copies each `GetIfTable2` row (`wil::unique_mib_iftable` releases the table): LUID,
  octets each way, type, up, connected, and the hardware and filter flags. The table has one row per
  filter layer as well as per adapter; the snapshot's delta selects the rows. A call takes about
  4 ms (measured on a test host with 138 rows), so it runs on the ambient worker.

## ETW calls

`etw_calls.h` wraps the documented controller, consumer and TDH calls that
[`etw`](../etw/README.md) builds on: static imports (`advapi32`, `tdh`), no probe. The session
settings, the system-logger mode, stacks and state requests are in [docs/etw.md](docs/etw.md).

- `StartSession` starts a real-time session, in system-logger mode when asked, with query
  performance counter time stamps; `StartRealTimeSession` is the same with the system's buffer
  settings. Without administrator rights or Performance Log Users membership it fails with
  `ERROR_ACCESS_DENIED`.
- `EtwSession::Stop` stops the session by its handle and returns the losses the stop call reports,
  the session's final counts. It releases the handle on success and when the session is not running
  (`ERROR_WMI_INSTANCE_NOT_FOUND`), and keeps it on any other failure. `StopByName` makes the same
  call by the session's name and releases the handle alike. The destructor stops a session still
  held, by its name when the handle fails.
- `OpenRealTimeTrace` hands each event to an `EtwEventSink` as an `EtwEvent`. Its time stays a query
  performance counter value (`PROCESS_TRACE_MODE_RAW_TIMESTAMP`; without it `ProcessTrace` converts
  each time to system time). Its stack can be one part of two ([docs/etw.md](docs/etw.md#stacks)).
  Its payload, its stack and its system record are valid during the callback only, and
  `QueryEventLayout` (`TdhGetEventInformation`) reads the record, so call it there.
- `ProcessRealTimeTrace` blocks until its `EtwTrace` closes or the session stops.
- `ListSessionNames` doubles its `QueryAllTracesW` array on `ERROR_MORE_DATA`, up to 1,024 sessions.

## Restart event

`RestartEvent::Create` makes a manual-reset event, `Local\QInternals.Restart.<32 random hexadecimal
digits>`. The elevated instance gets the digits on its command line and sets the event once its
window shows. With over-the-shoulder elevation that instance runs as another account, which the
default security descriptor refuses, so the event's own (`D:P(A;;0x2;;;BA)`) lets Administrators set
it and grants nothing else.

A process of the event's owner can rewrite that descriptor and set the event early: the old window
then closes before the new one shows. `SignalRestart` accepts 32 hexadecimal digits only and adds
the prefix itself, so a command line can lead an elevated instance to set another event only through
an object-namespace link planted under that exact name. It reads nothing and waits for nothing.

## Owner types

Every resource has one owner, chosen by the API that returns it. A call site checks the failure
value its API returns.

| API | Owner | Failure value |
|---|---|---|
| `OpenProcess`, `OpenThread`, `OpenProcessToken`, `CreateEventW`, `CreateFileMappingW` | `wil::unique_handle` | null |
| `CreateFileW` | `wil::unique_hfile` | `INVALID_HANDLE_VALUE` |
| `GetIfTable2` | `wil::unique_mib_iftable`: `FreeMibTable` | null |
| `CreateToolhelp32Snapshot` | `wil::unique_tool_help_snapshot` | `INVALID_HANDLE_VALUE` |
| `FindFirstFileExW` | `wil::unique_hfind` | `INVALID_HANDLE_VALUE` |
| `CryptCATAdminAcquireContext2` | `wil::unique_hcatadmin` | null |
| `CryptCATAdminEnumCatalogFromHash` | `SystemCatalogs` (`signatures.cpp`): `CryptCATAdminReleaseCatalogContext` with its admin context | null |
| `WinVerifyTrust` (`WTD_STATEACTION_VERIFY`) | `wil::unique_wintrust_data`: `WTD_STATEACTION_CLOSE` | null state handle |
| `RegOpenKeyExW` | `wil::unique_hkey` | null |
| `GetModuleHandleExW` (adds a reference) | `wil::unique_hmodule` | null |
| `MapViewOfFile` | `wil::unique_mapview_ptr<void>` | null |
| `LocalAlloc` and APIs that return `LocalFree` memory | `wil::unique_hlocal` | null |
| `OpenSCManagerW`, `OpenServiceW` | `wil::unique_schandle` | null |
| `StartTraceW` | `EtwSession`: stops the session (`ControlTraceW`) | 0 |
| `OpenTraceW` | `EtwTrace`: `CloseTrace` | `INVALID_PROCESSTRACE_HANDLE` (all bits set) |

A class in a public header cannot hold a WIL type: `ProcessHandle`, `KernelEvent`, `RestartEvent`
and `OwnedThreadHandle` keep the handle and close it in their destructors.

`wil::unique_handle` and `wil::unique_hfile` both treat null and `INVALID_HANDLE_VALUE` as empty, so
neither releases a failed call's result; a `ptr == nullptr` check on a `CreateFileW` result still
misses the failure. Only this library and its tests create ETW handles: `src/etw_owner_access.h`
wraps one in its owner.

`OwnersTest` checks a failed call of `OpenProcess`, `CreateFileW`, `RegOpenKeyExW`,
`GetModuleHandleExW`, `MapViewOfFile` and `OpenServiceW`; for `CreateToolhelp32Snapshot` and the ETW
owners it checks the failure value without a failed call, and for `OpenThread`, `OpenProcessToken`,
`CreateEventW` and `FindFirstFileExW` nothing. It cannot tell the two HANDLE owners apart. The
`HMODULE`, `HLOCAL` and service owners have no handle count to check after release.

Core targets compile with `NOUSER`, under which WIL's `wil/resource.h` does not compile as
shipped: it declares its window owners whenever `winuser.h` defined `_WINUSER_`, which
`winuser.h` does under `NOUSER` too. `qi_apply_core_definitions` (`cmake/QiFlags.cmake`) defines
`__WIL__WINUSER_` and `RESOURCE_SUPPRESS_STL` so the block is skipped. `RESOURCE_SUPPRESS_STL`
also removes every `wil::shared_*` and `wil::weak_*` owner from core targets. COM headers
(`combaseapi.h`) do not compile under `NOUSER`, so `wil::com_ptr` and the COM initialization
owner are not available in a core target.

## Scoped token state

`ScopedPrivilege::Enable` adjusts the calling thread's impersonation token when the thread has
one, otherwise the process token. The destructor restores the privilege's earlier state in that
token, so it can run on any thread. A token without the privilege fails with
`ERROR_NOT_ALL_ASSIGNED`: `AdjustTokenPrivileges` reports that through `GetLastError` while
returning success.

Scopes in one token must end in reverse order: each restores the state it found, so an outer scope
that ends first disables the privilege under an inner one. The process token has one scope per
privilege, held by the program's entry point for the process life (`SeDebugPrivilege`).
`qinternals.exe` enables `SeDebugPrivilege` in its start-up task, and `qi.exe` in the start-up of
`qi handles`, `qi modules` and `qi network` (not `--version`), so an elevated run opens processes
whose security descriptor does not admit Administrators and reads the kernel drivers' bases. An
unelevated token does not hold it: `qi modules` then lists what `PROCESS_QUERY_LIMITED_INFORMATION`
and `PROCESS_VM_READ` reach. A narrower
scope runs inside a `ScopedImpersonation` on its own thread.

`ScopedImpersonation::Self` gives the calling thread a copy of the process token
(`ImpersonateSelf`), so a `ScopedPrivilege` inside it changes that thread only.
`RevertToSelf` acts on the calling thread, so the object must be destroyed on the thread that
created it; destruction on another thread terminates the process. Nesting is not supported:
the inner revert ends the outer impersonation.

There is no WOW64 redirection scope: file system redirection applies to 32-bit processes, and
QInternals ships x64 and ARM64 builds only.

## Undocumented interfaces

The first use of any undocumented interface resolves all of them from `ntdll` with `GetProcAddress`
(`src/nt/ntdll.cpp`); an export the running build lacks stays null. The declarations in
`src/nt/ntdll.h` are written from the System Informer NT headers (phnt, MIT, license in
`src/nt/LICENSE-phnt.txt`), only those in use. A query whose result varies in size runs through
`nt::QueryGrowing`, which grows a `std::vector<std::byte>` on `STATUS_INFO_LENGTH_MISMATCH`,
`STATUS_BUFFER_OVERFLOW` or `STATUS_BUFFER_TOO_SMALL` up to 64 MiB (256 MiB for the system handle
table). Results are copied out with
`nt::ReadAt` and `nt::StringInBuffer`, which check bounds and need no alignment.

### Probes

`RunProbes` calls one probe per registered interface (`src/probes/probes.cpp`) and reports each
as available or "unavailable on this Windows build" with the reason. A feature chooses its
implementation from the report and does not call an interface the report lists as unavailable.
`QueryProcessFlags` and `QueryMappedFileName` are called without consulting the report, each
checking its own reply.
`RunProbes` blocks while it walks the system handle table and loads `psapi.dll`: call it from a
worker.

A probe resolves the export, calls it on this process, a probe event, `HKLM\SOFTWARE` or the Windows
directory, and checks the decoded answer as the table says: against a documented API where one
exists, otherwise against a known value or bounds (a counter never goes down between two reads, for
example). The process entry and `CommitLimit` comparisons are retried once, since their values can
change between the reads.

The probe of the `SystemProcessInformation` layout compares this process's entry with documented
calls made before and after the query. Its upper bound on `WorkingSetPrivateSize` needs
`PROCESS_MEMORY_COUNTERS_EX2::PrivateWorkingSetSize`: 19045 accepts the structure and leaves the
field 0, and a 0 read skips the bound, which only weakens the check.

A 64-bit layout probe reads this process through its row and compares every field a reader uses
(`src/layouts/layout_check.h`). A WOW64 layout probe only finds the row; the WOW64 check runs at the
first WOW64 read ([Layout tables](#layout-tables)).

| Interface | Checked against |
|---|---|
| `RtlGetVersion` | Build number not 0 |
| `NtQuerySystemInformation(SystemExtendedHandleInformation)` | The probe event's handle, its access and a nonzero type index |
| `NtQueryObject(ObjectTypesInformation)` | The documented `ObjectTypeInformation` name of the probe event |
| `NtQueryObject(ObjectNameInformation)`, `NtQueryKey(KeyNameInformation)` | The name of `HKLM\SOFTWARE` |
| `NtQueryInformationFile(FileVolumeNameInformation)` | The Windows directory's device: `QueryDosDeviceW` of its drive |
| `NtQueryInformationProcess(ProcessCommandLineInformation)` | `GetCommandLineW` |
| `NtQueryInformationProcess(ProcessBasicInformation, extended)` | The full structure returned, `UniqueProcessId` equal to `GetCurrentProcessId`, `IsSecureProcess` clear |
| `NtQueryVirtualMemory(MemoryMappedFilenameInformation)` | This executable's file name |
| `NtQueryVirtualMemory(MemoryImageInformation)` | `ImageNotExecutable` clear on this executable, set on `System32\cmd.exe` mapped with `LOAD_LIBRARY_AS_IMAGE_RESOURCE` |
| `NtQueryInformationThread(ThreadQuerySetWin32StartAddress)` | The calling thread's start address lies in a module of this process |
| PEB loader and `RTL_USER_PROCESS_PARAMETERS` layouts, 64-bit and WOW64 | [Layout tables](#layout-tables) |
| `SystemProcessInformation` layout | Documented calls on this process |
| `SystemProcessorPerformanceInformation` and `SystemInterruptInformation` layout | Bounds, and one entry per processor of the thread's group |
| `SystemPerformanceInformation` layout | Bounds, and `CommitLimit` from `GetPerformanceInfo` |

A new undocumented interface gets an entry in `kProbes` (`src/probes/probes.cpp`) and a row here.

### Layout tables

A structure whose layout can differ by build has a table in `src/layouts/<structure>.cpp`: rows
of a build range, a process width (64-bit or WOW64), the offsets, and the builds the offsets
were verified on, per host architecture. `layouts::FindRow` returns the row for a build or
null; with no row, the features reading that structure are unavailable on the build. The newest
row of each width ends at `kOpenEnded` and covers every later build; the rows below it keep
closed ranges. ARM64 rows are unverified until the hosted ARM64 runner runs the native-access
tests.

| Table | Structures | Builds | Verified |
|---|---|---|---|
| `peb_loader.cpp` | PEB, `PEB_LDR_DATA`, `LDR_DATA_TABLE_ENTRY`, `LDR_DDAG_NODE` | 19041 and later | x64: 19045, 20348, 26100, 26300 |
| `process_parameters.cpp` | `PEB.ProcessParameters`, `RTL_USER_PROCESS_PARAMETERS` | 19041 and later | x64: 19045, 20348, 26100, 26300 |
| `system_information.cpp` | The fields `winternl.h` leaves reserved in `SYSTEM_PROCESS_INFORMATION`, `SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION`, `SYSTEM_INTERRUPT_INFORMATION` and `SYSTEM_PERFORMANCE_INFORMATION`; 64-bit only (QInternals reads its own system). Entry sizes are `winternl.h`'s, not row fields | 19041 and later | None |

A row is checked against a live process on every build missing from its verified list. A WOW64
reader takes its rows from `CheckedWow64Rows`, not `FindRow`.

| Width | Check | When | On a mismatch |
|---|---|---|---|
| 64-bit | `CheckPebLoaderRow`, `CheckLoadCountInThisProcess` and `CheckProcessParametersRow` on this process | Every startup, by the probe, verified build or not; a failed loader check runs once more, since the walk takes no loader lock | The probe reports the layout unavailable |
| WOW64 | `CheckPebLoaderRow` and `CheckProcessParametersRow` on a 32-bit `SysWOW64\cmd.exe` started for it (`RunWow64LayoutCheck`) | The first `CheckedWow64Rows` call on a build missing from either row's verified list; the result is kept for the process. The call blocks for up to 15 s; its stop token ends it, and the next call checks again | `CheckedWow64Rows` fails, so every WOW64 read is unavailable; without `SysWOW64` it fails with `ERROR_NOT_SUPPORTED` |

Each field a reader uses is compared with a documented value where one exists; the rest have
bounds only:

| Field | Compared with |
|---|---|
| `DllBase`, `FullDllName`, `BaseDllName`, `SizeOfImage` | `K32EnumProcessModulesEx`, `K32GetModuleFileNameExW`, `K32GetModuleInformation`; the first entry is the executable at `PEB.ImageBaseAddress` |
| `LoadTime` | Between `GetProcessTimes` creation and now, with 1 s of slack on each side |
| `Flags` | Bounds: `InLegacyLists`, `InIndexes` and `InExceptionTable` set, `MarkedForRemoval`, `LoadInProgress` and `ProcessAttachFailed` clear (`PlausibleLoaderFlags`) |
| `LoadReason` | Bounds: -1 or 0 to 9 |
| `DdagNode` | The node's `Modules` list holds the entry's `NodeModuleLink` |
| `LDR_DDAG_NODE.LoadCount` | 64-bit: rises by one when `psapi.dll` is loaded a second time. WOW64: bounds only, nonzero |
| `CommandLine`, `ImagePathName`, `CurrentDirectory` | `GetCommandLineW` and the other documented calls, or the values the child was started with |
| `Environment` | Holds the `SystemRoot` value this process reports |
| `EnvironmentSize` | Bounds: at least the block's length, at most 16 MiB, within its memory region (`VirtualQueryEx`) |

`ObsoleteLoadCount` is in the loader row but read by no reader, so no check covers it. The
child prints one line before the check reads it, so its static imports are loaded; it inherits
only its two pipe ends (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`). The `Wow64Child` owner terminates
the child and closes its handles on every path.

### System information decoders

The `system_information.cpp` rows are checked by their probes at every startup
([Probes](#probes)). Every row field ends inside its entry (`static_assert`). The decoders
bounds-check every entry, and a reply that breaks one of these rules fails the query with
`ERROR_INVALID_DATA`:

- A `SystemProcessInformation` entry, its name and each `NextEntryOffset` stay inside the reply. An
  offset must be a multiple of 8 and pass the entry.
- A process ID must fit 32 bits; the reason names `UniqueProcessId` or
  `InheritedFromUniqueProcessId`.
- The two processor replies must hold the same number of whole entries, so a grown entry is refused.

The thread records after a process entry refuse nothing: records that do not fit the entry, or whose
process ID is not the entry's, leave that process's `suspended` unknown. `winternl.h` declares the
record (`SYSTEM_THREAD_INFORMATION`) but not the meaning of its state and wait reason.

`SystemProcessorPerformanceInformation` returns the calling thread's processor group only: on a
system with more than 64 logical processors the per-processor counters cover one group (assumed for
`SystemInterruptInformation` too; not measured, since no test host has more than one group).

### Reading another process

The loader readers read through `RemoteMemory` (`src/remote_memory.h`): `ProcessRemoteMemory`
calls `ReadProcessMemory` through the `SystemCalls` (`system_calls.h`) its caller gives, which can
end a read that does not return ([workers README](../workers/README.md#reads-of-other-processes));
`BufferRemoteMemory` serves a byte buffer to the tests and the
`loader_walk` fuzz target. `layouts::ReadLoaderList` walks `InLoadOrderModuleList` from a PEB and
reports where the walk ended (`LoaderWalkEnd`), never a hang:

| End | When |
|---|---|
| `kComplete` | Back at the head, whose Blink names the last entry |
| `kTooLong` | The link cap reached (`kMaxLoaderEntries`, 16,384, for `ReadLoaderLists`), or 8 MiB of names: 500 modules with paths of 200 characters have 0.2 MiB |
| `kCycle` | A link to an entry already decoded |
| `kChanged` | A link of 0, an entry or name that cannot be read, or a Blink that does not name the entry before it: the walk takes no loader lock |

`ReadLoaderLists` reads the native list and, for a WOW64 process, the PEB32 list
(`CheckedWow64Rows`), each once more when it ended `kChanged`, and `PEB.ImageBaseAddress`
(`LoaderLists::image_base`). `ReadMappedRegions` walks
`VirtualQueryEx` on a `PROCESS_QUERY_LIMITED_INFORMATION` handle, one entry per image or mapped
allocation, named by `GetMappedFileNameW`, up to 262,144 allocations and 64 MiB of names a process
(`RegionLimits`; a browser has some 5,000 with 1 MiB); past either the list is marked `cut`.
`ReadKernelDrivers` fails with
`ERROR_PRIVILEGE_NOT_HELD` when every base is 0 (withheld from a token without administrator
rights; measured on 26300), and names only drivers with a nonzero base: the lookup by base would
give a 0 base whichever driver it meets first.

`layouts::ReadFirstLoaderEntries` and `layouts::ReadProcessParameters` decode a live process
through a row for the layout checks; the first follows at most the number of loader links it is
given and fails on `kCycle` or `kChanged`. Until the
target's loader normalizes the parameters block, `Flags` lacks `RTL_USER_PROC_PARAMS_NORMALIZED`
and each string's `Buffer` is an offset from the block; `ReadProcessParametersAt` adds the
block address in that case. Memory read from another process is untrusted: `ReadProcessBytes`
fails unless every byte is read, and every field is bounds-checked against the bytes read.

## Tests

| Executable | ctest label | Needs |
|---|---|---|
| `qi_native_test` | none | Standard user |
| `qi_native_native_access_test` | `native-access` | Standard user |
| `qi_native_online_test` | `online` | The Internet; neither the gate nor CI runs it |
| `qi_native_admin_test` | `admin` | Elevated; a file symbolic link needs no developer mode there |

The executable is `qi_native_test` where the area names no other.

| Area | Guards |
|---|---|
| Owners, token state | Owner failure values and handle counts; a scope restores the state it found |
| `KitsFeedbackTest`, `LocalMachineRedirectTest` | The setting in a private hive: absent, 0, 1, other types, the second key alone. The redirect hides both keys and restores `HKLM`, for another thread and after an exception too |
| `CallHidingFeedbackTest` | With a mock in place of `SymInitializeW`: the redirect is on during the call and off after it, also when the call fails; when the redirect cannot be set, the call never runs |
| `HeldNamesTest` | A held folder that is made a mount point leads no call outside it; the owner-only repair changes the folder alone; a new file's access list and whose it takes over; an open of a locked file ends |
| `PinnedFileTest` | Another content and a link to the right content are refused; a held file cannot be written, replaced, renamed or deleted; a file open for writing is refused |
| `DevicesTest` (`native-access`) | The Windows folder's volume listed, fixed |
| `FileIdentityTest` | With `FileIdInfo` failing as on FAT32, a FAT32 volume's ID is the volume serial and file index; an NTFS volume, a failed file system read, a failed `GetFileInformationByHandle` and another `FileIdInfo` error give an error |
| `OpenFileTest` | Opened with read sharing alone, a file cannot be renamed and another reader still opens it; a replaced file is read as it was opened; a write by another program shows in a second identity, one of the same size with its last write time set back too; a pipe server can only identify the reader; the final path as an NT device path |
| `CatalogSearchTest`, `DecidingSignatureTest` | Over fake searches: SHA-1 after SHA-256, the catalog that decides among several, a search that fails part way; which of the file's own results are searched for, and that only a catalog that verifies replaces one |
| `SignatureChainTest` | A chain whose root the machine does not trust, made by a chain engine with that root alone: the code of an untrusted root in place of 0, at any time, any other code kept; an expired root judged at its signer's time |
| `ConsoleOutputTest` | Into a file as stdout: a lone surrogate replaced and the output going on, exact CSV, marked text; marks in every line for a console |
| `SignaturesTest` | Cache only: an unsigned file, a signature in a catalog and one in the file, both also through the NT path, a changed copy of each, a changed signature value; the handle count after repeated checks |
| `SignaturesOnlineTest` (`online`) | The servers give the revocation status of the shipped `dbghelp.dll` |
| Files | Links and second hard links are refused; the replace leaves no temporary file and changes the `FileStamp`; a file that cannot replace its target takes the first free name, keeps its temporary name without one, and leaves nothing after a stop at any move; a file held by another program takes its own name once let go, keeps its temporary name past 5 s of a test clock and is canceled by a stop at any move, and the errors of `MoveFileExW` that tell which file is held; a temporary file that stays is logged; only a failure of a file in use is tried again, up to the bound and not past a stop; `OnLocalDrive` over each form, a share and a pipe in each spelling |
| `ListDirectoryTest`, `EmptyFolderTest` | A folder of more names than one read returns, listed twice; an empty folder removed by its name in the held folder; one that holds a file, a mount point and one another program has open or locks stay |
| `InheritedSecurityTest` | In a chosen folder that is not the user's, an elevated run's new folders and file have inherited entries only, at each level; in the user's own, or unelevated, they are owner-only; entries that would let another account write leave nothing made; a subfolder that is there keeps its access list |
| `PrivateFolderTest` | Folders and files made, moved, read and deleted by handle, owner-only; a missing parent made with the security of the folder above, never through a junction; under `kChecked` an elevated run makes one or two missing folders below a folder of the user only, and uses an existing one; a folder Everyone can write refused at the root and below, naming the SID; a folder above that Everyone can delete refused under `kChecked` only, leaving nothing made, and `DELETE` counted except on a volume root; a held file neither replaced nor deleted; a junction, a second hard link, `..` and a separator refused |
| `FoldersTest` | Files and junctions are refused, also in an earlier component; a OneDrive or deduplication tag is not a link; a held folder and its parent cannot be renamed, and the folder can be once released; the owner-only DACL is created, repaired and read back; the user's own folder told from another account's; the environment does not choose the profile folder |
| Restart event | Each way the wait ends, and the names it refuses |
| Layout readers, query buffers | Row lookup, parameter blocks in both forms and the WOW64 check cache, which keeps no canceled check |
| `LoaderWalkTest` | Over a buffer: whole 64-bit and WOW64 lists, an empty list, each `LoaderWalkEnd`, an unreadable PEB, buffer reads outside the bytes |
| `FuzzCorpusTest` | The `loader_walk` and `process_params` seeds through their harnesses, each to its expected outcome |
| `SystemInformationTest` | A cut reply, a name outside it, a parent PID past 32 bits, and a next-entry offset that is unaligned, past the end or inside the same entry are refused |
| `EndpointDecodersTest` | Each family's row, no rows, a reply shorter than its header, a row count past the reply, bytes past the last row |
| `EtwCallsTest` | What `OpenRealTimeTrace` asks of `OpenTraceW`: raw event times, and the caller's sink |
| `EtwStackTest` | The match id and the addresses of a 64-bit and a 32-bit item, of a cut one and of one past the bound; no item, and an item of another type; the bytes of the stack filter |
| `CharacterKindTest` | Letters, marks and digits of several scripts; punctuation, symbols and hidden characters are neither |
| `ReverseNameTest`, `DnsNameTest` | The PTR name of an IPv4, IPv4-mapped and IPv6 address; a lookup already stopped sends no query |
| `DnsNamesOnlineTest` (`online`) | A name over IPv4 and IPv6; an address without one ends before the bound; a query given up at a bound of 0 |
| `EndpointsTest` | 1,000 loopback listeners of this process in one IPv4 TCP table read from a 64-byte first buffer; the owner module of a listener; a UDP socket; the service names of ports 80/TCP and 53/UDP |
| `ProcessesTest`, services, system information | Queries against documented calls on this process and system |
| `DiskCountersTest` | Over scripted disks: a disk failing every read left out without a listing, the listing again after `kDiskRelist`, a failed listing returned and retried on the next read |
| System totals | `DiskCounters` and `ReadAdapters` on this system through the `snapshot` sources (`SystemTotalsLiveTest` in [`src/snapshot`](../snapshot/README.md)) |
| `HandlesTest` | This process's handles in the table (grown from one byte) with their types; named and unnamed objects, a key, the devices of the pipe root and `NUL`, and process, thread and token targets read through duplicates; a closed handle value refused |
| String table, text, threads, console, stack capture | Each helper's contract. `MakeStackCapture`'s choice reads the hang watchdog's thread, or under emulation fails with the unavailable text; `UnavailableStackCapture` is tested directly on every host |
| `ProcessImageTest` (`native-access`) | This process's flags decode: neither secure nor ending |
| Layout rows, WOW64 check (`native-access`) | Each row covering the running build matches a live process, a planted wrong offset fails, and a stop ends the WOW64 check |
| Probe report (`native-access`) | Every probe is available on a build in `kVerifiedBuilds`; prints the report |
| `SystemLayoutTest` (`native-access`) | The class 5 check refuses each offset moved by 8 bytes, naming the field. The decoder's 32-bit check refuses the shifted parent when any process on the host runs outside session 0, otherwise the Toolhelp32 comparison does |
| `SuspendedProcessTest` (`native-access`) | The suspended state read from this build's thread records |
| `ModulesTest` (`native-access`) | This process's loader list (ntdll above 4 GiB); the region walk with a data view whose handles are closed; an image-resource mapping not executable; a module unlinked from the load-order list present in the regions only; a cycle written into an idle child's list reported `kCycle`; a WOW64 child's two lists sharing its executable; the driver list; the file mapped at a base, and none at 0; a region walk cut at its limits |
| `qi_native_admin_test` | `SeDebugPrivilege`, ETW session stop and trace close, a file symbolic link refused by the reads and the append, the owner `CreateOwnerOnly` sets and accepts, and, with `SeDebugPrivilege` enabled, the drivers' bases and the kernel first; `FatVolumeTest`: on a FAT32 VHD that diskpart makes and detaches, a file's ID is the same through its path and an open handle, and is its file index where `FileIdInfo` fails there (skipped where it reads); `InheritedSecurityAdminTest`: in a folder of Administrators and SYSTEM, new folders and a file belong to Administrators and give the user nothing |

`qi_native_testing` (`testing/include`, sources in `src/testing`) holds the test fixtures:

- `LoopbackSocket`: the listeners, connected pairs and UDP sockets on a loopback address with an
  ephemeral port that the endpoint tests open.
- `ThreadCycles`: the processor time of the calling thread, for the capture's benchmark.
- `WorkingSetBytes`: this process's physical memory, for the test of an idle record channel.
- The module fixtures the module tests link: a module loaded as a module, without references or as
  an image resource; the unlink routine, which takes one entry out of this process's load-order list
  under the loader lock and relinks it; and a write that links a child's last loader entry back to
  its second. The tests load the fixture DLLs `qi_add_test_dll` builds (`test/support/modules`).

A row test skips on a build outside its range, and the WOW64 tests skip where WOW64 is not
installed. Each handle-count assertion follows a first run of the same calls, which opens handles
later runs reuse (process creation does). The default test presets leave out the `admin` label;
`scripts\gate.ps1` runs it in its `admin` step.

`scripts\native-lane.ps1` runs `qi_native_native_access_test`, `qi_native_admin_test` and
[etw](../etw/README.md#testing)'s `ClassicLayoutsAdminTest` on the builds other than the development
host's: it builds one Hyper-V VM (19045, 20348 or 26100) from installation media, runs the
executables elevated and the probe test as a standard user, copies the output out, and deletes the
VM and its disk.
