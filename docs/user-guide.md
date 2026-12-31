# QInternals User Guide

How to use the QInternals window, `qinternals.exe`. The [README](../README.md) gives an overview, and
[Command line](command-line.md) describes `qi.exe`.

- [Network use](#network-use)
- [Processes tab](#processes-tab)
- [Handles and Modules tabs](#handles-and-modules-tabs)
- [Network tab](#network-tab)
- [Activity capture](#activity-capture)
- [Signature checks](#signature-checks)
- [Symbol server](#symbol-server)
- [Settings folder](#settings-folder)

A character that does not show, or that changes the direction of the text around it, appears as
`U+FFFD` in the window: see [Characters that do not show](command-line.md#characters-that-do-not-show).

## Network use

These features use the network:

| Feature | Network use | How to turn it off |
|---|---|---|
| Address names on the Network tab and in `qi network` | Windows looks up the name of each remote address. For a public address it asks only DNS; for an address of your own network it can also ask that computer ([Host names](command-line.md#host-names)). The tab looks up only the rows on screen | Clear **Options > Resolve Addresses** (on by default); add `-n` to `qi network` |
| [Signature checks](#signature-checks) | Revocation data, and any issuer certificate a signature lacks, from the servers named in the certificates. Windows can also download an update of its trusted root certificates from Microsoft | Clear **Options > Check Revocation Online** (on by default); add `-c` to `qi modules` |
| [Symbol server](#symbol-server) | Downloads of symbol files from the server set in **Options > Symbols...** | No server is set by default |

## Processes tab

The Processes tab shows the process tree with a filter, highlights, columns and live counters. The
lower pane shows the handles or modules of the selected process.

The **Memory %** column shows each process's share of memory. Two more columns show activity, about
three seconds behind. They need QInternals to run as administrator, and show **(administrator)**
otherwise:

| Column | Shows |
|---|---|
| **Network** | The process's network traffic in Mbps, without loopback traffic, which stays inside the computer |
| **Disk** | What the process reads from and writes to the disks, in MB/s |

Some disk activity of a program shows on **System** instead:

- Windows often reads a file ahead of a program. That reading shows on **System**, not on the program.
- What a program writes can show on the program or on **System**.

The column headers show totals for the whole computer: **CPU**, memory in use on **Memory %**, disk
activity on **Disk**, and the network adapters' traffic on **Network**.

## Handles and Modules tabs

- The Handles tab searches the open handles of every process by name and type.
- The Modules tab searches the loaded modules and mapped files of every process by path.

[`qi handles`](command-line.md#qi-handles) and [`qi modules`](command-line.md#qi-modules) run the same
searches in a terminal.

## Network tab

The Network tab shows every TCP and UDP endpoint. It updates while it is open and marks new, changed
and closed rows. [`qi network`](command-line.md#qi-network) lists the endpoints in a terminal.

When QInternals runs as administrator, the tab also shows each connection's bytes and rates:

- Rates are about three seconds behind.
- The counts run while this tab or the Processes tab's **Network** column shows. After both were
  hidden, they start again from zero.

## Activity capture

The window has no activity capture yet. To record file, registry, process and network activity, use
[`qi capture`](command-line.md#qi-capture).

## Signature checks

QInternals checks a file's signature only when you request it. By default, a check contacts
certificate servers. To prevent this, first set up [offline checks](#check-signatures-offline).

| To check | Do this |
|---|---|
| The files of the processes and modules on screen | Select **Options > Verify Signatures** (off by default). The Processes tab then shows the **Verified Signer** column, and the lower pane's module list the **Verified** column. The checks run in the background |
| Every file a Modules tab search finds | Select **Verify**, then **Search** |
| One process or module | Right-click it and select **Verify Signature**. The result shows in the status bar |
| Every file a `qi modules` search finds | Run `qi modules -s` or `qi modules -u` ([qi modules](command-line.md#qi-modules)) |

On the Modules tab, **Not verified only** hides the files whose verdict is `verified`, also with
`(image not compared: ...)`. Untrusted files and files with an unknown revocation status stay.

The **Description**, **Company** and **Version** columns and the **May be packed** highlight read
the file only and contact no server.

### Check signatures offline

By default, Windows contacts the servers named in a file's certificates for revocation data and
downloads any issuer certificate the signature lacks. To check offline, clear **Options > Check
Revocation Online** for the window, or add `-c` to `qi modules`. A file whose revocation status is
not in the Windows cache then reads `verified, revocation not checked online`.

An Auto-refresh of the Modules tab contacts no server.

### Files on a network share

Only these read a file on a network share:

- a Modules tab search with **Verify**
- **Verify Signature**
- `qi modules`

An Auto-refresh of a search with **Verify** reads no file on a share. Such a row shows
`(not checked: on a share)`, unless **Verify Signature** gave it a verdict.

### Signature verdicts

| Verdict | Meaning |
|---|---|
| `verified` | A trusted signature in the file or in a Windows catalog, with no certificate revoked |
| `verified, revocation not checked online` | As `verified`, checked offline, with no revocation data in the Windows cache |
| `verified, revocation unknown: ...` | As `verified`, checked online, with no answer from the servers |
| `unsigned` | No signature in the file or in a catalog |
| `damaged signature` | The file, or a catalog that lists it, has a signature that cannot be read in full |
| `not trusted: ...` | The reason, such as a file changed after it was signed or a root certificate that this computer does not trust, with the Windows error code, or `chain` and its error bits |
| `revoked` | A certificate of the signature was revoked |
| `(could not be read: ...)` | The error |
| `(changed during the check)` | The file's content, name, links or attributes changed during the check |
| `image in memory differs from its file (...)` | A process's main image, the program it was started from, runs code its file does not contain |
| `image in memory not fully compared` | The file has a trusted signature, but the process maps it too many times to compare each mapping. No difference was found in the compared ones |
| `(not checked: on a share)` | An automatic check (Auto-refresh, or **Options > Verify Signatures**) skipped a file on a network share, or the process reports a path that is not on a local drive |
| `(no file)` | The row has no path |

`image in memory not fully compared` can be followed by `, revocation unknown`, or by an error in
parentheses: the reason a part could not be read or compared.

The signer name proves nothing unless the verdict starts with `verified` or is `image in memory not
fully compared`.

A root certificate that only the current user trusts does not count: any program the user runs could
have added it. Such a file reads `not trusted: untrusted root certificate (0x800B0109)`. Root
certificates that a domain, an organization's policy or an administrator installed for the computer
count.

### What a verdict covers

A verdict is for the file on disk when the check runs. A process can have loaded a different file
from that path, or changed its file after it started.

- Where a row shows `(mapped file: ...)`, the path the process reports names another file. The
  verdict is for the mapped file.
- Where Windows does not name the mapped file, the verdict is for the path the process reports, and
  only on a local drive.
- A program that renames or replaces its file during the check gets its own file's verdict or
  `(changed during the check)`. For files on a network share and files mapped as data, QInternals
  compares only the name.

### Comparison with the image in memory

The window, and `qi modules -s` for a process's main image, also compare the headers and the
read-only code of the image in memory with its file. This detects a process whose file was changed
after it started, as Process Herpaderping and Process Doppelganging do.

| Verdict | What it tells you |
|---|---|
| `image in memory differs from its file (...)` | The image in memory is not that of the file, or QInternals could not read or find a part of it. The signature of the file and the signer name prove nothing about the process |
| `image in memory not fully compared` | QInternals found no difference, but did not compare every part. The rest can differ |
| A verdict followed by `(image not compared: ...)` | The verdict is for the file only. The text gives the reason, for example that QInternals cannot open the process |

These programs can read `image in memory differs from its file (...)` without a changed file:

- An AnyCPU .NET Framework program, because Windows rewrites its headers as it loads it.
- A program under a debugger, which writes its breakpoints into the code.

QInternals does not compare:

- read-only data and writable code
- a section that Windows writes as it loads a program
- code outside the file's mappings
- loaded modules
- changes made after the check

## Symbol server

QInternals downloads symbol (PDB) files from a symbol server that you set. No server is set by
default, and then no symbol request leaves the computer. In this version, only **Test** in the
Symbols dialog sends a request.

### Set a symbol server

The dialog accepts only a URL and a folder that meet the
[requirements](#server-url-and-cache-folder-requirements).

1. Select **Options > Symbols...**.
2. In **Server URL**, enter the server's `https://` address, or select **Microsoft's Server** to
   enter `https://msdl.microsoft.com/download/symbols`.
3. Optional: in **Cache folder**, enter or browse to the folder for downloaded files. The default
   is the `Symbols` folder in the [settings folder](#settings-folder). If QInternals cannot use the
   settings folder, there is no default, and you must enter a folder.
4. Select **Test**. QInternals downloads the PDB file of this computer's `ntdll.dll` and resolves
   one address in it. The result line states `downloaded` or `found in the cache`. **Stop** or
   **Cancel** ends the download at once.
5. Select **OK**.

**Clear Cache** deletes the PDB files in the cache folder; a file in use is kept.

### Server URL and cache folder requirements

If the dialog rejects the URL or the cache folder, it states the reason.

- The URL must start with `https://` and must not contain a user name, password, query, fragment,
  space, backslash or control character.
- The cache folder must be a full path on a drive, without `;` or a control character.
- QInternals creates a missing folder readable by your account only.
- QInternals uses an existing folder only when no other account owns it or can write to it, and a
  folder you choose only when no other account can rename a folder above it.

When QInternals runs as administrator:

- It creates a missing folder that you choose only inside your user profile folder or in a folder
  that your user account owns. For another place, select **Open** once when QInternals runs without
  administrator rights, or choose a folder in your user profile.
- When you choose an existing folder that is not yours, such as a shared cache, the PDB files and
  folders that it adds get the access rights of that folder. If those rights let another account
  change them, QInternals adds nothing and states the reason.

### What a symbol request contains

- A request carries the PDB file name and its key (GUID and age) in the URL and the user agent
  `QInternals/<version>`. Nothing in it identifies the user or the computer.
- QInternals sends no credentials, so a request to a server that requires them fails.
- Requests go through the proxy Windows is set to use.
- A redirect is followed only to an `https://` address.
- A download is kept only when it is the PDB file requested.
- **Help > Save Diagnostics...** records whether a server is set, never its address, and the log
  never names it.
- QInternals does not read `_NT_SYMBOL_PATH`, `_NT_SYMBOL_PROXY` or the `SYMSRV_*` variables.

### Files without symbol names

QInternals reads PDB files in a separate process of its own that has restricted rights, so that a
damaged or malicious file cannot act with the rights of QInternals. Files of Windows and installed
programs have a process of their own, so up to two more `qinternals.exe` processes appear. Each ends
60 seconds after its last lookup.

QInternals shows no symbol names in these cases:

- A file makes that process fail: none from this file until you restart QInternals.
- These processes fail 16 times in total: none from any file until you restart QInternals.
- QInternals runs from a network share. To see symbol names, copy QInternals to a local drive and
  start it there.

**Help > Show Log** states the reason for a failure, without the name of the file.

## Settings folder

`qinternals.exe` and `qi.exe` keep their settings, the debug log file (in the `logs` folder) and the
default symbol cache (in the `Symbols` folder) in the settings folder:

| Copy | Settings folder |
|---|---|
| Portable: the program's folder holds `portable.txt` or `qinternals.conf` | The program's folder |
| Any other | `%LOCALAPPDATA%\QInternals` |

`qi --version` prints the settings folder.

### Settings folder as administrator

When `qi.exe` or `qinternals.exe` runs as administrator, it uses `%LOCALAPPDATA%\QInternals` only
when one of these is true:

- Your local application data folder is inside your user profile folder. This is the Windows default.
- Your user account owns the local application data folder. Ownership by the Administrators group does
  not count.

In other cases, and when the folder cannot be opened, the run uses the default settings and saves no
settings and no log file. Both programs show the reason. To keep settings, do one of the following:

- Move your local application data folder back into your user profile folder.
- Use a portable copy: create an empty file named `portable.txt` beside `qinternals.exe`.
