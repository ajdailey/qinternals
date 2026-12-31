# Symbol session and downloads

The DbgHelp session, the rules for loading DLLs and the download request, in `symbols.h`,
`kits_feedback.h`, `loader_rules.h` and `https_get.h` of [`native`](../README.md).

## Symbol session

`SymbolSession::Open(folder)` loads `msdia140.dll` and `dbghelp.dll` from `folder`, the program's
own, and opens a DbgHelp session. `msdia140.dll` reads the PDBs: without it `dbghelp.dll` names
nothing from a PDB (measured on 26300). Nothing links `dbghelp.lib`: the functions are resolved from
the loaded module. [`enrich`](../../enrich/README.md) owns the one session and runs its calls one at
a time.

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
folder of that PDB ([enrich](../../enrich/README.md#symbol-server)). It ignores the PDB path the
image records (`SYMOPT_IGNORE_CVREC`), which can name a share, `_NT_SYMBOL_PATH`, and symbol stores
found by folder layout, and shows no dialog. It refuses an image on a network drive or share, and an
image folder or PDB folder whose name holds `;`, which separates search paths. Only the drive is
checked: a folder link on a local drive that leads to a share passes. A lookup cannot be
interrupted. After the first one `msdia140.dll` stays loaded until the process ends, also when the
session is closed: `dbghelp.dll` keeps a reference to it (measured).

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
([enrich](../../enrich/README.md#symbol-engine)). The DLL loads are left out.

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

`EntryPointTest` ([startup](../../startup/README.md#testing)) fails when a program's entry point
does not start with the call, or its image lacks the link flag below.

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
