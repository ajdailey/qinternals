# Private folders

`private_folder.h` of [`native`](../README.md): folders no other account can write in, for the
symbol cache.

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
