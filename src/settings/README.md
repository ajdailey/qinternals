# settings

`qinternals.conf` and the folder it lives in. `SettingsStore` loads and saves the immutable
`Settings` value in the folder a `SettingsLocation` names. A core library over `native` and
`common`; load and save block and must run on a worker.

## Settings location

`ChooseLocation` picks one implementation at startup:

| Implementation | Chosen when | Folder |
|---|---|---|
| `PortableLocation` | The executable's folder holds `portable.txt` or `qinternals.conf` (a file, not a folder) | The executable's folder |
| `InstalledLocation` | Otherwise | `QInternals` in the user's local application data folder, normally `%LOCALAPPDATA%\QInternals` |

The folder holds `qinternals.conf`, the `logs` folder and the diagnostics zip. Every read and write
in it must run under a `Hold` and name a file in the held folder
([native](../native/README.md#files-and-folders)): it then works in that folder also when a path to it
leads elsewhere by then. Only a writer passes `Create::kIfMissing`, so a run
that writes nothing (`qi --version` without `-l`) creates nothing.

`PortableLocation::Hold` follows any junction or symbolic link, the folder itself included, and
holds the target: whoever controls the executable's folder controls the executable. Portable mode
writes nothing outside the executable's folder.

`InstalledLocation::Hold` creates the folder with the security its parent gives it. It refuses:

- a junction or symbolic link at the folder or on the way to it: the handle's final path must name
  the folder;
- a settings folder that is the executable's folder or inside it, where a `qinternals.conf` would be
  the portable marker for every user of that copy. A local application data folder at or inside the executable's
  folder is refused before anything is created; one naming the executable's parent, once the folder
  is held. Final paths are compared, the executable's folder followed through any junction; two in
  different forms (a DOS name and a volume GUID name) count as inside;
- in a run as administrator, a local application data folder that is neither in the user's profile
  folder nor owned by the user (`native::CheckFolderOfUser`,
  [native](../native/README.md#files-and-folders)), since the user's registry chooses that folder.
  `Hold` checks this each time, before it creates anything.

`ChooseLocation` runs the last check too, also when the folder cannot be opened, so such a run gets no
location (`NoLocation::unusable_folder`, with `not_of_user` for the reason): no settings file, no
`logs` folder and no default symbol cache. A run without administrator rights and portable mode skip it.

The folder comes from Windows (`native::LocalAppDataFolder`), not from the environment, which the
program that starts QInternals sets. When Windows names none, installed mode fails and both programs
run on defaults.

## File format

UTF-8 `key=value` lines, as `ParseSettings` reads them:

- One leading BOM is dropped; lines end in LF or CRLF; blank lines and lines starting with `#`
  are skipped.
- A key is `[A-Za-z0-9._-]+`; the value is everything after the first `=`, verbatim.
- `version=1`; a missing `version` reads as 1, so an empty portable marker is a valid file. A
  number above 1 is a later version's file (`kNewerVersion`); anything else is malformed.
- A list is indexed keys, `<prefix>.0`, `<prefix>.1` and so on, read up to the first missing index.
- Refused: over 1 MiB, over 1,000 keys (each change of a setting copies them all, some on the UI
  thread), invalid UTF-8, a line without `=` or with a bad key, a CR inside a line, a
  duplicate key, a `version` other than 1.

`SerializeSettings` refuses what `ParseSettings` would not read back and anything over 1 MiB or
1,000 keys.
`Settings` keeps keys this version does not read, so a save preserves them. When a change would make
the file too large or give it too many keys, `SettingsStore::Save` leaves keys out until it fits
(`detail::MakeRoom`), with one WARN for the run:

1. Keys this version does not read, from the last. `LongestValueOf` names those it reads: under
   `processes.column_sets.` only `0` to `19`, under `processes.highlight.` only the categories and
   their colors.
2. Keys it reads whose value is longer than any it writes: 32,767 characters for the `symbols.` keys,
   4,096 for the others. A column set keeps its key with an empty value, which is no set, as a
   missing number ends the list.

What is left always fits, so another program cannot stop the saves or push out a choice by filling
the file.

| Key | Values | Default |
|---|---|---|
| `log.file` | `true`, `false` (Help > Debug Log File) | `false` |
| `network.columns` | As `processes.columns`, the Network tab's columns (View > Columns on that tab) | The default columns: Process through Received |
| `network.order` | `<column>.asc` or `<column>.desc` (a header click on the Network tab); no key is the tables' key order | None |
| `network.resolve` | `true`, `false` (Options > Resolve Addresses) | `true` |
| `processes.column_sets.<n>` | `<columns> <name>`: a value as `processes.columns`, a space, the set's name (View > Column Sets); an unreadable set is left out, and so is a name past the 20th | None |
| `processes.columns` | `<column>:<width>` in display order, separated by commas, the width at 96 DPI, held between 20 and 4000 (View > Columns); a column that is unknown or has no readable width is left out, and a value with none left reads as the default. The default layout writes no key | Process, PID, CPU, Memory %, Private, Working, I/O, Disk, Network, User, GDI Objects, USER Objects, Description |
| `processes.heatmap` | `true`, `false` (View > Heatmap Shading) | `false` |
| `processes.highlight.<category>` | `true`, `false`, with a category of `exiting`, `new`, `suspended`, `protected`, `packed`, `packaged`, `job`, `service`, `dotnet`, `own` (View > Highlight Colors) | `true` |
| `processes.highlight.<category>.<theme>` | `#rrggbb`, with a theme of `light` or `dark` | The category's color for the theme |
| `processes.interval_ms` | `500`, `1000`, `2000`, `5000`, `10000` (View > Update Interval) | `1000` |
| `processes.lower_pane` | `true`, `false` (View > Show Lower Pane) | `true` |
| `processes.lower_view` | `handles`, `modules` (View > Lower Pane) | `handles` |
| `processes.order` | `tree`, or `<column>.asc` or `<column>.desc` (the Processes tab's order) | `tree` |
| `processes.pseudo_rows` | `true`, `false` (View > Show Pseudo Rows) | `true` |
| `signatures.online` | `true`, `false` (Options > Check Revocation Online) | `true` |
| `signatures.verify` | `true`, `false` (Options > Verify Signatures) | `false` |
| `symbols.cache` | A full drive path without `;` (Options > Symbols); a value the dialog would refuse reads as the default | `Symbols` in the settings folder |
| `symbols.server` | An `https://` URL without user information, query or fragment (Options > Symbols); a value the dialog would refuse reads as none. Save Diagnostics writes `<set>` in its place (`kWithheldFromDiagnostics`) | None: no symbol request leaves the computer |
| `view.theme` | `light`, `dark`, `system` (View > Theme) | `system` |

Outside the two column keys and the `symbols.` keys, a value the table does not list reads as the
default. A highlight switch or color at its default has no key, so a changed default reaches a user
who did not choose.
The column names (Memory % is `memory_percent`, Network `network`, Disk `disk`) are in
`services/src/processes_view_setting.cpp`, which reads every `processes.` value.

## Load and save

`SettingsStore::Load` returns defaults when the file is missing or cannot be used, and never loses
the file:

| File | Load | Saves |
|---|---|---|
| Malformed, over 1 MiB or over 1,000 keys | One WARN | The first copies the file to `qinternals.conf.invalid`; for a copy that fails, see the next table |
| `version` above 1 (a later QInternals) | One WARN | Disabled: the file is never overwritten |
| Not readable (access, a link), or still open in another program after about 250 ms | One WARN | Disabled for the run, no quarantine |

`Save` writes a temporary file in the same folder and renames it to the file
(`native::WriteFileReplacing`, tried 10 times 25 ms apart on a sharing violation or access denied).
The store takes one call at a time. `DetachedSave` gives one save as a call that uses nothing of the
store, for the shutdown, which can leave its thread behind.

A failed save disables saving for the run only when trying again would fail alike or lose data:

| Failure | Saving |
|---|---|
| The settings folder is refused (a link, the executable's folder in installed mode) or cannot be created | Disabled, one WARN |
| Access denied: this user may not write the folder or the file, the file is read-only, or a folder has its name | Disabled, one WARN |
| A write-protected medium | Disabled, one WARN |
| The copy to `qinternals.conf.invalid` fails, but for a file in use | Disabled, one ERROR |
| `ERROR_SHARING_VIOLATION`: another program has the file, its copy or the folder open, whatever its access; `ERROR_LOCK_VIOLATION` while the copy is made: it locked a part of the file | Enabled |
| Any other, such as a full disk | Enabled |

While saving stays enabled, the first failure is one WARN and the next ones are DEBUG until a save
succeeds, which is one INFO line. The caller saves again
([services README](../services/README.md#settings-flush)). Once disabled, `Save` fails without
logging. `Load` reads a file in use, open elsewhere or with a part locked, again every 25 ms until 250 ms have passed, on the worker
of the start-up. A file it still cannot read disables saving: its choices are unknown, and a save
would replace them.

## Testing

| Test | Guards |
|---|---|
| `SettingsFileTest` | The format and each refusal, the cap, the limit on keys, and `view.theme`; replays the `settings` fuzz seeds |
| `LocationTest` | The choice of folder and what `Hold` refuses; an executable folder reached through a junction works in both modes; an elevated run uses a folder in the profile or of the user only, at each `Hold`, and creates nothing in another; `%LOCALAPPDATA%` changes nothing |
| `MakeRoomTest` | The keys a save leaves out over the limits on keys and bytes, and those it keeps: a choice stays beside junk under its family's name, an overlong value of a key that is read goes, and the column sets after an overlong one stay. In services, `SettingKeysTest` checks that `LongestValueOf` covers every key the program writes, and that the user's column sets outlive a save beside an overlong one |
| `StoreTest` | The file is never lost, a change is saved in a file at the limit on keys, and a folder or file that cannot be used logs one WARN or ERROR, not one per save; the executable's folder is never written in installed mode |

The `settings` fuzz target (`fuzz/settings`) checks that what parses serializes and parses back to
the same values.
