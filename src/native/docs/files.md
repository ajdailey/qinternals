# Files and folders

`files.h`, `folders.h`, `replacing_file.h`, `open_file.h`, `known_folder.h`, `run_user.h` and
the file identity of `devices.h` in [`native`](../README.md).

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

## ReplacingFile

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

## HeldDirectory

- `HeldDirectory` holds a folder open without delete sharing. `Open` does not follow a reparse point
  and checks the final path; `FinalPath::kFollow` follows a junction, for the executable's own
  folder. `CreateOwnerOnly` creates the folder owner-only, owned by the token's user, with the DACL
  set on the held handle. The set changes the folder alone, never what it holds or a link in it
  names. `OpenIn` opens a folder in a held one, creating it if asked. `CreateOwnerOnly` refuses an existing folder of another owner than that user, SYSTEM or
  the Administrators group.

While held, the folder and the folders above it refuse rename and delete. A process of the same user
can still make an empty held folder a mount point, so names in it are used through its handle only.

## Folders of the user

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

## Local drives and files other processes name

`OnLocalDrive` accepts `X:\...`, with or without `\\?\`, and `\\?\Volume{...}\...`, on a root
`GetDriveTypeW` calls fixed, removable, CD-ROM or RAM disk. Every other form is refused unread: Windows reaches a
server or a pipe through many spellings (`\/server`, `\\?\GLOBALROOT\GLOBAL??\UNC\...`,
`\\?\pipe\...`). `OpenFile::Sharing::kRead` opens a file that others may read alone, so nobody renames, writes or deletes
it while the handle is open. `OpenFile` and `QueryFileIdentity`, which open files other processes name, set
`SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION`: a pipe server behind such a name can identify
this program and not act as it.

## File identity and final paths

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
