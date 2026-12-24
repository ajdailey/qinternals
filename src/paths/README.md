# paths

NT path translation, file identity and the paths on a share. `PathMap` turns the NT paths the system reports into the
drive, UNC and registry forms an operator reads, and back; `Identify` returns the identity that
`enrich` caches by and `unlock` matches holders by. A core library over `native`; every Win32 call
is in `native` (`devices.h`, `text.h`).

## Path map

`PathMap` is built from its `DeviceSource` at construction. `SystemDeviceSource` reads
`QueryDosDeviceW` for `A:` to `Z:`, `GetWindowsDirectoryW` and the process token's user SID;
tests pass a fixed table. Prefixes match on whole path components, ignoring case, longest first:

| NT prefix | Display form |
|---|---|
| A drive letter's device (`\Device\HarddiskVolume3`), mapped network drives included | `C:` |
| `\Device\Mup`, `\Device\LanmanRedirector` | `\` (UNC: `\\server\share`) |
| `\??\`, `\DosDevices\`, `\GLOBAL??\` | The DOS form: `C:\...`, `\\server\...` for `UNC\`, `\\?\` before anything else (`\\?\Volume{...}\`) |
| `\REGISTRY\MACHINE` | `HKLM` |
| `\REGISTRY\USER\<own SID>_Classes` | `HKCR` |
| `\REGISTRY\USER\<own SID>` | `HKCU` |
| `\REGISTRY\USER` | `HKU` |
| `\SystemRoot` | The Windows directory |

Two letters on one device display as the earlier letter. `ToDisplay` returns a path no prefix
covers unchanged, and every path unchanged under `PathStyle::kNt`.
`Devices` returns the table in use: the drives, the Windows directory and the user SID.

`ToNt` takes drive, UNC, `\\?\` and `\\.\` paths and `HKLM`, `HKCU`, `HKCR`, `HKU` and their long
names. It fails with `ERROR_PATH_NOT_FOUND` for a letter with no device and `ERROR_BAD_PATHNAME` for
a relative path, another root, a substituted drive more than four deep, and `HKCU` or `HKCR` when
the user SID could not be read. A substituted drive (`\??\C:\folder`, `\??\UNC\server\share`)
resolves through its target, at most four deep. A mapped network drive translates to its
`\Device\LanmanRedirector\;Z:...` target, not the `\Device\Mup\server\share` name its open files
carry (assumed): a caller comparing NT paths of open files translates through UNC.

A miss rebuilds the table and retries: an NT path under `\Device\` that no prefix covers (a volume
or network drive added since the last build), or a drive letter with no device. A rebuild runs at
most once per `min_rebuild` (1 s) after the last build, on the thread that missed. It queries 26 DOS
devices and the process token: call `PathMap` from a worker, never the UI thread.

Any number of threads call one `PathMap` at once. Readers copy the table pointer under
`table_mutex_`; the rebuild reads the source holding only `rebuild_mutex_`, then swaps the pointer.
A miss during a rebuild waits for it and retries with the new table.

## File identity

`Identify` opens the path with `FILE_READ_ATTRIBUTES`, every share mode and
`FILE_FLAG_BACKUP_SEMANTICS`, so another process's open does not block it and a folder opens too.
`FileIdentity` holds the volume serial number and 128-bit file ID (`FileIdInfo`; ReFS uses all 128
bits; on a FAT volume without `FileIdInfo`, the 64-bit file index), the last write time, the change
time and the size.
`SameFile` compares volume and file ID: two hard links to one file are the same file, and a file
replaced by a move over its name is not. `operator==` also compares the times and the size, so a
cache keyed by it misses after a write in place. FAT keeps the last write time to 2 s (Documented,
"File Times"), and its change time is Assumed no finer: a write that keeps the size within one 2 s
step leaves `operator==` true. The change time moves also when `SetFileTime` sets
the last write time back, and with a rename, a new link or an attribute change, which leave the
content as it was.

`Identify` over a `native::OpenFile` reads the identity through that open handle.

## Shares

`OnShare` tells from a path alone whether an open of it can reach a server, which can hold the open
without end, or a pipe; work that starts by itself leaves such a file out. A path is local only in a
form known to stay on this computer, with or without `\\?\GLOBALROOT` before an NT path:

- `\Device\<name>\...`, `<name>` the device of a fixed, removable, CD-ROM or RAM disk volume Windows
  lists (`LocalDevices`, over `native::QueryVolumeDevices`, read again at most once a second when a
  name is not found). A redirector of any vendor, a pipe, a mailslot or an unknown device is a share,
  and so is a disk device outside the volume list, such as a shadow copy or an ImDisk drive: lazy
  checks leave its files out;
- `\SystemRoot\...`;
- a Win32 path `native::OnLocalDrive` accepts, also after `\??\`, `\GLOBAL??\` or `\DosDevices\`.

Every other form counts as a share. A folder link on a local drive that leads to a share passes. A path
a process states, which can be anything, is held to `native::OnLocalDrive` alone.

`GlobalDrivePath` turns `X:\...`, as Windows gives a process's image path, into
`\\?\GLOBALROOT\GLOBAL??\X:\...`, which skips the drive letters of the logon session: any process of
the session can point one elsewhere (`DefineDosDeviceW`), and Windows looks there first. A letter
that exists in the session alone is then not found (assumed; not yet checked on Windows).

## Testing

| Test | Covers |
|---|---|
| `PathMapTest` | Translation both ways over a fixed table and on this system; unknown drives and relative paths refused; the rebuild interval |
| `FileIdentityTest` | Hard links share an identity, a replaced file gets a new one; a folder; a missing file's error; handle count unchanged |
| `OnShareTest`, `GlobalDrivePathTest` | Each path form of a share, every spelling of a server or a pipe and an unknown form, local files also through `GLOBAL??`; the drive form alone made global; a volume's device local, the redirectors of five vendors, pipes, mailslots and an unknown device not, one read per interval |
