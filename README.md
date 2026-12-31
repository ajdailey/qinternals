<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/icons/app/qinternals.svg">
  <img src="assets/icons/app/qinternals-light.svg" alt="QInternals logo" width="96" height="96">
</picture>

# QInternals

[![CI](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml)
[![Coverage](https://raw.githubusercontent.com/ajdailey/qinternals/badges/coverage.svg)](https://github.com/ajdailey/qinternals/actions/workflows/ci.yml?query=branch%3Amain)
[![CodeQL](https://github.com/ajdailey/qinternals/actions/workflows/codeql.yml/badge.svg?branch=main)](https://github.com/ajdailey/qinternals/security/code-scanning)
[![License](https://img.shields.io/github/license/ajdailey/qinternals)](LICENSE)

QInternals is a Windows application for inspecting processes, open handles, loaded modules and
network endpoints. It has a desktop program, `qinternals.exe`, and a command-line program,
`qi.exe`. QInternals needs no kernel driver, sends no telemetry and needs no account.

No release exists yet. The current build provides:

- The Processes tab: the process tree with a filter, highlights, columns and live counters, and a
  lower pane with the selected process's handles or modules. The **Memory %** column shows
  each process's share of memory. Two more columns show activity, about three seconds behind. They
  need QInternals to run as administrator, and show **(administrator)** otherwise:
  - **Network**: the process's network traffic in Mbps, without loopback traffic, which stays inside
    the computer.
  - **Disk**: what the process reads from and writes to the disks, in MB/s. Windows often reads a
    file ahead of a program. That reading shows on **System**, not on the program. What a program
    writes can show on the program or on **System**.

  The column headers show totals for the whole computer: **CPU**, memory in use on **Memory %**, disk
  activity on **Disk**, and the network adapters' traffic on **Network**.
- The Handles tab, and `qi handles`: a search of the open handles of every process by name and type.
- The Modules tab, and `qi modules`: a search of the loaded modules and mapped files of every
  process by path.
- The Network tab, and `qi network`: every TCP and UDP endpoint. The tab updates while it is open,
  marks new, changed and closed rows and, when QInternals runs as administrator, shows each
  connection's bytes and rates. Rates are about three seconds behind. The counts run while this tab
  or the Processes tab's **Network** column shows, and start again from zero after both were hidden.
- `qi capture`: records the file, registry, process and network activity of every process and writes
  it to a CSV file or a capture file. It needs administrator rights. A capture file can be converted
  to CSV later, on any PC and without administrator rights.
- File versions and signature checks in both programs ([Signature checks](#signature-checks)).

The window has no activity capture yet, and file unlocking is not available yet.

These features use the network:

| Feature | Network use | How to turn it off |
|---|---|---|
| Address names on the Network tab and in `qi network` | Windows looks up the name of each remote address. For a public address it asks only DNS; for an address of your own network it can also ask that computer. The tab looks up only the rows on screen | Clear **Options > Resolve Addresses** (on by default); add `-n` to `qi network` |
| Signature checks | Revocation data, and any issuer certificate a signature lacks, from the servers named in the certificates. Windows can also download an update of its trusted root certificates from Microsoft | Clear **Options > Check Revocation Online** (on by default); add `-c` to `qi modules` |
| Symbol server | Downloads of symbol files from the server set in **Options > Symbols** | No server is set by default ([Symbol server](#symbol-server)) |

## Signature checks

QInternals checks a file's signature only when you request it:

| To check | Do this |
|---|---|
| The files of the processes and modules on screen | Select **Options > Verify Signatures** (off by default). The Processes tab then shows the **Verified Signer** column, and the lower pane's module list the **Verified** column. The checks run in the background |
| Every file a Modules tab search finds | Select **Verify**, then **Search**. **Not verified only** hides the files whose verdict is `verified`, also with `(image not compared: ...)`; untrusted files and files with an unknown revocation status stay |
| One process or module | Right-click it and select **Verify Signature**. The result shows in the status bar |
| Every file a `qi modules` search finds | Run `qi modules -s` or `qi modules -u` ([Command line](#command-line)) |

By default, Windows contacts the servers named in a file's certificates for revocation data and
downloads any issuer certificate the signature lacks. To check offline, clear **Options > Check
Revocation Online** for the window, or add `-c` to `qi modules`. A file whose revocation status is
not in the Windows cache then reads `verified, revocation not checked online`. An Auto-refresh of
the Modules tab contacts no server.

The **Description**, **Company** and **Version** columns and the **May be packed** highlight read
the file only and contact no server.

A file on a network share is read only by a Modules tab search with **Verify**, by **Verify
Signature** and by `qi modules`. An Auto-refresh of a search with **Verify** reads no file on a
share: such a row shows `(not checked: on a share)`, unless **Verify Signature** gave it a verdict,
which stays while the same file is mapped there.

### Signature verdicts

| Verdict | Meaning |
|---|---|
| `verified` | A trusted signature in the file or in a Windows catalog, with no certificate revoked |
| `verified, revocation not checked online` | As `verified`, checked offline, with no revocation data in the Windows cache |
| `verified, revocation unknown: ...` | As `verified`, checked online, with no answer from the servers |
| `unsigned` | No signature in the file or in a catalog |
| `damaged signature` | The file, or a catalog that lists it, has a signature that cannot be read in full |
| `not trusted: ...` | The reason, such as a file changed after it was signed or a root certificate that this computer does not trust, with the Windows error code, or `chain` and the certificate chain's error bits where the chain is the reason |
| `revoked` | A certificate of the signature was revoked |
| `(could not be read: ...)` | The error |
| `(changed during the check)` | The file's content, name, links or attributes changed during the check |
| `image in memory differs from its file (...)` | A process's main image runs code its file does not contain |
| `image in memory not fully compared` | The file has a trusted signature, but the process maps it too many times to compare each mapping. No difference was found in the compared ones. With `, revocation unknown`, the revocation status is unknown too. An error in parentheses is the reason one of the compared ones could not be read or compared in full |
| `(not checked: on a share)` | An automatic check (Auto-refresh, or **Options > Verify Signatures**) skipped a file on a network share, or the process reports a path that is not on a local drive |
| `(no file)` | The row has no path |

The signer name proves nothing unless the verdict starts with `verified` or is `image in memory not
fully compared`.

A root certificate that only the current user trusts does not count: any program the user runs could
have added it. Such a file reads `not trusted: untrusted root certificate (0x800B0109)`. Root
certificates that a domain, an organization's policy or an administrator installed for the computer
count.

### What a verdict covers

- A verdict is for the file on disk when the check runs. A process can have loaded a different file
  from that path, or changed its file after it started.
- When the path a process reports names a different file from the one mapped at the module's
  address, the verdict is for the mapped file, and the row shows `(mapped file: ...)`. This happens
  when the file was renamed after it was loaded, or the process changed its own module list.
- When Windows does not name the mapped file, the verdict is for the path the process reports, and
  only on a local drive: a process can report a path that leads to a server or a pipe.
- QInternals opens the file at the path Windows gives for the process or module and locks that path
  against rename for a moment. A program that renames or replaces its file during the check gets
  its own file's verdict or `(changed during the check)`. Files on a network share and mapped data
  files are not locked; for them, QInternals compares only the name.

The window, and `qi modules -s` for a process's main image, also compare the image in memory with
its file: the headers and the read-only code, in each mapping of the file. This detects a process
whose file was changed after it started, as Process Herpaderping and Process Doppelganging do.

- A difference, or part of a mapping that cannot be read once the process is open, reads `image in
  memory differs from its file (...)`.
- When a process maps its file many times, QInternals compares up to 1 GB of these mappings. If more
  are left and it finds no difference, the verdict is `image in memory not fully compared`.
- A running process that maps no image of its file reads `image in memory differs from its file (no
  mapping of the file)`.
- The verdict keeps `(image not compared: ...)` with the reason for a process QInternals cannot open
  for reading, a secure (IUM) process, whose memory no other process can read, and a process that
  exits during the check.
- In `qi modules -s`, a process that renames its file, or whose file name cannot be read before or
  after the listing, reads `(image not compared: main image not identified)`.
- Not compared: read-only data, writable code, the `fothk` section that Windows writes as it loads a
  program, code outside the file's mappings, loaded modules, and changes made after the check.
- An AnyCPU .NET Framework program can read `image in memory differs from its file (...)`, because
  Windows rewrites its headers as it loads it. So can a program under a debugger, which writes its
  breakpoints into the code.

## Building

QInternals is written in C++23. Building needs Windows on x64, Visual Studio Build Tools 2026,
clang-format and clang-tidy 22.1.8, CMake 3.28 or later, Ninja and Git. From a developer prompt with
the Spectre-mitigated libraries:

```powershell
scripts\fetch-symbol-dlls.ps1
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release
```

`scripts\gate.ps1` runs every check: formatting, static analysis, builds, tests, sanitizers and
fuzzing. [Building QInternals](docs/building.md) covers the requirements, presets, test lanes and
gate steps; [Continuous integration](docs/ci.md) covers what runs on hosted runners.

## Command line

```
qi [-d error|warn|info|debug|trace] [-l] --version
qi [-d ...] [-l] handles [-p <pid or name>] [-t <type>] [-r] [-a] [-n] [-v] [[--] <pattern>]
qi [-d ...] [-l] modules [-p <pid or name>] [-r] [-n] [-v] [-s] [-u] [-c] [[--] <pattern>]
qi [-d ...] [-l] network [-p <pid or name>] [-n] [-v]
qi [-d ...] [-l] capture [-o <file.csv|file.qic>] [--seconds <n>] [--costly] [--no-stacks]
qi [-d ...] [-l] capture --load <file.qic> [-o <file.csv>]
```

Run `qi.exe` from Command Prompt or PowerShell, as administrator to read other users' processes and
to record with `qi capture`. `qi` without a command, with an unknown option or with an option
missing its value or with a wrong one prints the problem and the usage line to stderr and exits with
code 2.

| Option | Effect |
|---|---|
| `--version` | Prints the version, the Windows build, the process architecture and elevation, the settings folder and the symbol DLLs |
| `-d <level>` | Writes log messages at `<level>` and above to stderr: `error`, `warn` (the default), `info`, `debug` or `trace` |
| `-l` | Also writes the debug log file, in the `logs` folder of the settings folder: `%LOCALAPPDATA%\QInternals`, or the folder of `qi.exe` when that folder holds `portable.txt` or `qinternals.conf` |

### Settings folder as administrator

When `qi.exe` or `qinternals.exe` runs as administrator, it uses `%LOCALAPPDATA%\QInternals` only in
these cases:

- Your local application data folder is inside your user profile folder. This is the Windows default.
- Your user account owns the local application data folder. Ownership by the Administrators group does
  not count.

In other cases, and when the folder cannot be opened, the run uses the default settings and saves no
settings and no log file. `qi` prints the reason to stderr, and QInternals shows a message in the
status bar. To keep settings, do one of the following:

- Move your local application data folder back into your user profile folder.
- Use a portable copy: create an empty file named `portable.txt` beside `qinternals.exe`.

### qi handles

`qi handles` lists the handles whose name contains `<pattern>`, ignoring case, or every named
handle when no pattern is given. File names show drive letters, and registry keys `HKLM`, `HKCU`,
`HKCR` or `HKU`; the pattern matches either that form or the NT form.

| Option | Effect |
|---|---|
| `-p <pid or name>` | One process: a PID, or the start of the process name, as `handle.exe -p` |
| `-t <type>` | One object type, such as `File`, `Key` or `Section` |
| `-r` | `<pattern>` is a regular expression of at most 1,024 characters, without back-references or look-around |
| `--` | The next argument is the pattern, also when it starts with `-` |
| `-a` | Also lists the handles without a name, with the reason where a name could not be read, as `handle.exe -a` lists every type |
| `-n` | NT paths (`\Device\HarddiskVolume3\...`) instead of drive letters |
| `-v` | CSV with a header line, as `handle.exe -v` |

Each row shows the process, PID, type, handle value and name. A handle whose name cannot be read
shows the reason: pending synchronous I/O, a protected process, access denied, a process that
exited, or a handle closed since the handle list was read. If the handles found take more than 1 GiB
of memory, the search stops with an error; search by process or type instead.

| Exit code | Meaning |
|---|---|
| 0 | The search completed |
| 1 | The search failed, writing the output failed, or Ctrl+C stopped the search |
| 2 | The command line or the pattern was rejected; the reason is on stderr |

### qi modules

`qi modules` lists the images and mapped data views of each process whose path contains
`<pattern>`. `-p`, `-r`, `--`, `-n` and `-v` work as for `qi handles`, and the exit codes are the
same.

A text row shows the process, PID, base address, size, kind and path. The kind is `image`,
`mapped` (a data view) or `resource` (an image loaded with `LOAD_LIBRARY_AS_IMAGE_RESOURCE`). The
CSV adds these columns:

| Column | Content |
|---|---|
| Architecture | `x86`, `x64`, `ARM64` or `other` |
| Relocation | `none`, `ASLR`, or `forced` for an image loaded at another address although it does not support ASLR |
| Preferred base | The address the image is built to load at |
| Lists | The loader lists that hold the image: `native`, `WOW64`, or `native and WOW64` |
| Load count | The load count Windows keeps for the module; 4294967295 for a module it never unloads |
| Load reason | Why the module was loaded, such as `static dependency`, `delay-load dependency` or `dynamic load` |

- A path that names a different file from the mapped one is followed by `(mapped file: ...)`.
- For a 32-bit process, a 32-bit image shows the file that is mapped, such as
  `SysWOW64\ntdll.dll`, where Windows reports `System32`.
- A protected process lists its images and views, with `(unavailable: protected process)` as the
  load count and reason.
- The System process lists the kernel drivers and the files mapped into it, such as `ntdll.dll`,
  when `qi` runs as administrator. Without administrator rights, Windows withholds the driver
  addresses, and stderr reports that the drivers were not listed.
- Files mapped into the System process that Windows gives no name for are not listed; stderr reports
  their number, or why such files may be missing. The exit code stays 0.
- A process whose memory cannot be read is reported on stderr, and the search continues.
- A process with too many mapped files to list is reported on stderr. The files listed before the
  limit are shown.

These options add the signature and version of each row's file:

| Option | Effect |
|---|---|
| `-s` | After each row: the file's verdict, signer, company, description and file version, separated by `\|`. A `\|` in a path or in one of these texts prints as `U+FFFD`. With `-v`, six more CSV columns; the last is the mapped file where the row's path names a different file. A version that cannot be read prints as empty columns, as for a file without one. The rows print once every file is checked |
| `-u` | As `-s`, but lists only the rows that are not plain `verified`. Rows with an unknown revocation status and rows without a file stay; a `verified` row with `(image not compared: ...)` does not |
| `-c` | With `-s` or `-u`: uses only the revocation data in the Windows cache and contacts no certificate server. Without `-s` or `-u`, it has no effect |

For example, to list the modules of the processes whose name starts with `explorer` that are not
plain `verified`, without contacting certificate servers:

```
qi modules -u -c -p explorer
```

Without `-c`, Windows contacts the servers named in the certificates for revocation data and
downloads any issuer certificate a signature lacks. A server that does not answer can hold one
check for 40 s or more. Four checks run at once, and Ctrl+C ends the run at any time. Files on a
network share are checked too. The verdicts are listed in [Signature checks](#signature-checks).

### qi network

`qi network` lists every TCP and UDP endpoint, IPv4 and IPv6, with its process.

| Option | Effect |
|---|---|
| `-p <pid or name>` | One process, as for `qi handles` |
| `-n` | Numeric addresses and ports; no name lookup |
| `-v` | CSV with a header line |

A text row shows the process, PID, protocol (`TCP`, `TCP6`, `UDP`, `UDP6`), local and remote end,
state and service. An IPv6 address shows in brackets. The host name of a remote address follows it in
parentheses, for example `198.51.100.7:https (mock.test)`. The CSV puts each port in its own column,
in decimal, and adds the socket's creation time in UTC. Its last column, **Remote name**, has the
host name.

- The process column reads `(no process)` for PID 0, which a connection in `TIME_WAIT` has, and
  `(exited)` for a socket whose process has ended.
- The service column shows the owner Windows reports for the socket: the service name for a
  service in a shared `svchost.exe`, and the file name for any other process.
- `qi network` reads the endpoint tables once and does not count bytes.

Without `-n`, `qi network` asks Windows for the host name of each remote address. Who is asked
depends on the address:

| Remote address | Who is asked |
|---|---|
| Your own network: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16, fc00::/7, fe80::/10 | The hosts file, then your DNS server. According to Microsoft, Windows then sends a NetBIOS request to the computer at that address |
| Public: every other address | The hosts file, then your DNS server. The remote computer is not asked |
| Unspecified or loopback | Nobody |

- An address is judged by its range. A computer on your network with a public address, such as a
  global IPv6 address, shows a name only if DNS or the hosts file has one. So does an address in
  100.64.0.0/10, which Internet providers share among customers.
- A port shows its name from the local services file where one is listed, which sends nothing, and
  otherwise its number.
- The rows print once every lookup has answered, or 5 s after the lookups start. An address without
  an answer by then prints without a name. Four lookups run at once.

Whoever controls an address's reverse DNS zone, or a computer of your network that answers for
itself, chooses the host name, so the name proves nothing. An answer that is an address, or has
characters a host name cannot have, is not shown. A computer of your network can have letters and
digits of any language in its name.

| Exit code | Meaning |
|---|---|
| 0 | Every endpoint table was read |
| 1 | An endpoint table could not be read (stderr names it after the rows), the list failed, writing the output failed, or Ctrl+C stopped the run |
| 2 | The command line was rejected |

### qi capture

`qi capture` records the file, registry, process and network activity of every process until you
stop it. Recording needs administrator rights. `qi capture` prints its messages to stderr.

To record activity to a file:

1. Open Command Prompt or PowerShell with **Run as administrator**.
2. Run `qi capture -o <file>`, for example `qi capture -o C:\Captures\mock.csv`. The end of the name
   sets the format: `.csv` for a CSV file, `.qic` for a [capture file](#capture-files).
3. Wait for `Recording. Press Ctrl+C to stop.` Activity before this line is not recorded.
4. Perform the actions to record.
5. Press Ctrl+C once. `qi` stops recording, prints the number of events and writes the file. Press
   Ctrl+C again only to cancel: no file is then written.

The file is complete when `qi` prints the number of rows written.

The events of a recording are those of every user of the computer. A new CSV or capture file can
therefore be opened only by you, by administrators and by Windows itself, whatever the folder allows.
When the file replaces one that admits fewer of these accounts and that you can read, it keeps that
file's permissions. To give the file to another user, copy it or change its permissions. A drive without
file permissions, such as a FAT32 or exFAT USB stick, does not restrict who can open it.

While `qi` records, the folder holds an empty file such as `mock.csv.1a2b3c4d.tmp`, and the folder
cannot be renamed. `qi` writes the events to this file at the end and then gives it the name you gave.

If you open the existing file in another program while `qi` records, `qi` cannot replace it. The file
then stays as it was, and `qi` writes the events to a new file in the same folder and prints its name,
for example `mock (2).csv`. The exit code is 0.

If the drive or the server was disconnected while `qi` recorded, connect it again before you stop the
recording. `qi` then writes a new file with the name you gave. The empty `.tmp` file can stay in the
folder; you can delete it.

A CSV file can be much larger than a capture file of the same events. When `qi capture --load` writes
a CSV file over 256 MB, it leaves 1 GB of the disk free, or 5% of a disk smaller than 20 GB. If the
file does not fit, `qi` prints the sizes, deletes what it wrote and leaves an existing file as it was.
The exit code is 1.

A new recording has no such limit: `qi` writes until the disk is full or the file has the largest
size the disk allows, which is 4 GB on a FAT32 disk. The recording is then lost. For a large
recording, choose `.qic` and convert it when there is enough space.

The new file keeps a temporary name such as `mock.csv.1a2b3c4d.tmp`, which `qi` prints, in two cases:

- Another program, for example a virus scanner, has the new file open when `qi` completes it, and does
  not close it within 5 seconds.
- `qi` cannot replace the existing file and cannot use a name from `mock (2).csv` to `mock (999).csv`.

The file is complete and the exit code is 0. When no other program uses the file, rename it.

| Option | Effect |
|---|---|
| `-o <file>` | Writes the events to this file, replacing an existing one. The name must end in `.csv` or `.qic`; with `--load`, in `.csv`. Recording does not start when the existing file is read-only or open in another program. Without `-o`, `qi` prints only the counts |
| `--seconds <n>` | Stops after `n` seconds of recording, a whole number from 1; Ctrl+C stops sooner |
| `--costly` | Also records volume queries and device control requests, which adds many events. Where Windows does not allow it, stderr reports the reason and the rest is recorded |
| `--no-stacks` | Records no call stacks. The file is smaller and has no **Stack** column |
| `--load <file.qic>` | Reads a capture file instead of recording. Use it alone or with `-o`, not with the other options |

The CSV file has one row for each event, with these columns:

| Column | Content |
|---|---|
| Time | The local time the event started, to 100 ns. The header gives the UTC offset, such as `Time (UTC+01:00)`; one offset applies to the whole file |
| Process, PID, TID | The process and thread that caused the event |
| Operation | What was done, such as `CreateFile`, `RegSetValue` or `UDP Send` |
| Path | The file, registry key or network addresses |
| Result | The result, such as `SUCCESS` |
| Detail | The details of the operation, such as the offset and length of a read |
| Duration | Seconds from start to end; empty where Windows reports no end |
| Parent PID, Command Line | On process events only |
| Stack | The call stack, the innermost frame first: the module and the offset in it, or an address where the module is not known |

- `(not captured)` stands for a value Windows did not report. A registry path that starts with `(not
  captured)\` lacks its first part. Some keys that were open before the recording started and some
  keys of programs in a Windows container have such a path. A command line that ends in `(cut
  short)` lacks its end.
- A row with only a time and a **Detail** such as `12 events dropped (buffer full)` marks a gap in
  the recording.
- When memory use reaches its limit, `qi` discards the oldest events and reports how many.
- At the end, stderr reports the events lost and whether the last events are missing.
- Closing the console window ends the recording without writing the file.
- Signing out or shutting down Windows ends `qi` without writing the file. After a sign-out, Windows
  can continue to record in the background. To stop it, run `qi --version` as administrator.
- If Windows ends `qi` while it records or writes the file, or another program has the new file open
  when you cancel, a file with the name of yours and an ending such as `.1a2b3c4d.tmp` can stay in the
  same folder. Delete it, unless `qi` reported that it is complete.
- If you cancel just as `qi` completes the file, `qi` can report that the file was not written although
  it was. Check the folder for the file and for a new one such as `mock (2).csv`.

#### Capture files

A capture file (`.qic`) contains all events that `qi` kept, compressed. Use it with the version of
QInternals that saved it: a later version may not open it. To keep a recording, convert it to CSV:

1. Run `qi capture --load <file.qic> -o <file.csv>`, for example
   `qi capture --load C:\Captures\mock.qic -o C:\Captures\mock.csv`. Administrator rights are not
   needed. In a terminal that has them, `qi` prints a line that says so.
2. Wait until `qi` prints the number of rows written.

Without `-o`, `qi` prints only the counts of the recording.

- The CSV file is the same as one written directly after the recording. It has the drive letters and
  the UTC offset of the PC that recorded, also when you convert it on another PC.
- Before you share a capture file, note that it contains more than the CSV file:
  - the command line of every process that has an event, also of one started before the recording. A
    command line can contain a password;
  - the full path of each program, and of each DLL in a stack. A path can contain a user name;
  - the Windows version and the UTC offset of the PC;
  - the security identifier (SID) of the user who recorded, when a recorded registry path contains
    it.
- `qi` does not read a file that is damaged, incomplete or saved in the format of another version of
  QInternals. It prints the reason, and the exit code is 1.

| Exit code | Meaning |
|---|---|
| 0 | The recording ended, or the capture file was read, and the file, if requested, was written. Check stderr for lost or missing events and for the file's name if it is not the one you gave |
| 1 | The recording could not start, for example without administrator rights; the capture file could not be read; the file could not be written; or the command was canceled |
| 2 | The command line was rejected |
| 0xC000013A | The console window was closed. Windows sets this code |

### CSV output

The names, paths and command lines in a CSV file are exact. Only a `'` is added where a spreadsheet
could otherwise run a text as a formula:

- before `=`, `+`, `-` or `@`, also in their full-width forms, at the start of a field and after a
  semicolon, tab or line break in it;
- before a tab or line break at the start of a field.

This protects a spreadsheet that splits the file at commas, semicolons or tabs. One set to split at
another character can still read part of a field as a formula: import the columns as text there.

### Characters that do not show

The window, the terminal and the log show each character that has no sign of its own, or that changes
the direction of the text around it, as `U+FFFD` (a question mark in a diamond in most fonts). A
program can use such characters to make its name look like another one. Text in every language, emoji
and combining characters are shown as they are.

- A CSV file or a capture file keeps the characters, and so does CSV that you send to a file or
  another program. CSV printed in a terminal has the marks.
- Text copied from the window keeps the characters.

## Symbol server

QInternals downloads symbol (PDB) files from a symbol server that you set. No server is set by
default, and then no symbol request leaves the computer. In this version, only **Test** in the
Symbols dialog sends a request.

To set a server:

1. Select **Options > Symbols**.
2. In **Server URL**, enter the server's `https://` address, or select **Microsoft's Server** to
   enter `https://msdl.microsoft.com/download/symbols`.
3. Optional: in **Cache folder**, enter or browse to the folder for downloaded files. The default
   is the `Symbols` folder in the settings folder (`%LOCALAPPDATA%\QInternals\Symbols`, or beside
   `qinternals.exe` for a portable copy). If QInternals cannot use the settings folder, there is no
   default, and you must enter a folder.
4. Select **Test**. QInternals downloads the PDB file of this computer's `ntdll.dll` and resolves
   one address in it. The result line names the address, the PDB file and its size, and states
   `downloaded` or `found in the cache`. **Stop** or **Cancel** ends the download at once.
5. Select **OK**.

If the dialog rejects the URL or the cache folder, it states the reason. The requirements:

- The URL must start with `https://` and must not contain a user name, password, query, fragment,
  space, backslash or control character.
- The cache folder must be a full path on a drive, without `;` or a control character. QInternals
  creates a missing folder readable by your account only. It uses an existing folder only when no
  other account owns it or can write to it, and a folder you choose only when no other account can
  rename a folder above it.
- When QInternals runs as administrator, it creates a missing folder that you choose only inside your
  user profile folder or in a folder that your user account owns. For another place, select **Open**
  once when QInternals runs without administrator rights, or choose a folder in your user profile. The
  dialog tells you when this is necessary.
- When QInternals runs as administrator and you choose an existing folder that is not yours, such as a
  shared cache, the PDB files and folders that it adds get the access rights of that folder. If those
  rights let another account change them, QInternals adds nothing and states the reason.

Requests go through the proxy Windows is set to use. A request carries the PDB file name and its
key (GUID and age) in the URL and the user agent `QInternals/<version>`; nothing in it identifies
the user or the computer. QInternals sends no credentials, so a server that requires them fails the
request. A redirect is followed only to an `https://` address, at most 5 times. A download is kept
only when it is the PDB file requested.

- **Clear Cache** deletes the PDB files in the cache folder; a file in use is kept.
- **Help > Save Diagnostics** records whether a server is set, never its address, and the log never
  names it.
- QInternals does not read `_NT_SYMBOL_PATH`, `_NT_SYMBOL_PROXY` or the `SYMSRV_*` variables.

## Targets

QInternals targets Windows 10 22H2 and LTSC 2021, Windows 11 and Windows Server 2022, on x64 and
ARM64. CI runs the ARM64 tests on an ARM64 runner; the GUI and administrator lanes run on x64 only.
The x64 build run emulated on ARM64 reports stack capture unavailable in its log; use the ARM64
build there. Each program is one executable with the C++ runtime linked statically. Beside them ship
Microsoft's `dbghelp.dll` and `msdia140.dll`, which read symbols. QInternals loads
these two from its own folder only, and only the files it was built with; without them it runs
with symbols unavailable. The first release is planned as a portable archive and an installer for
each architecture:

| Target | Portable archive | Installer |
|---|---|---|
| windows-x86_64 | `qinternals-<version>-windows-x86_64-portable.zip` | `qinternals-<version>-windows-x86_64-setup.exe` |
| windows-aarch64 | `qinternals-<version>-windows-aarch64-portable.zip` | `qinternals-<version>-windows-aarch64-setup.exe` |

## Layout

| Path | Contents |
|---|---|
| `apps/` | Entry points, manifests and resources of `qinternals.exe` and `qi.exe` |
| `src/common/` | Error codes, result type, the `LogSink` interface, process identity, CSV fields, text without hidden characters and version |
| [`src/native/`](src/native/README.md) | Native-access library: owner types, scoped token state, undocumented-interface probes and layout tables |
| [`src/workers/`](src/workers/README.md) | Thread pools, dedicated and terminable threads, the task wrapper, dispatchers and the ordered shutdown |
| [`src/log/`](src/log/README.md) | App log and debug log file |
| [`src/settings/`](src/settings/README.md) | Settings file and its location |
| [`src/startup/`](src/startup/README.md) | The start-up sequence both programs share |
| [`src/pe/`](src/pe/README.md) | PE header, export and version resource parsers, and the signs of a packed image |
| [`src/query/`](src/query/README.md) | The linear-time regular expression engine searches use |
| [`src/paths/`](src/paths/README.md) | NT path translation, file identity and the paths on a share |
| [`src/etw/`](src/etw/README.md) | Real-time and system-logger ETW sessions, their consumer threads, the event payload reader, the Kernel-Network and Kernel-Disk decoders, the map-file rundown and the cleanup of stale sessions |
| [`src/snapshot/`](src/snapshot/README.md) | Process, system, handle, module and endpoint snapshots, with the process handle cache |
| [`src/names/`](src/names/README.md) | Handle names, the type table and the reasons for names that cannot be read |
| [`src/enrich/`](src/enrich/README.md) | Signature verdicts and version facts of files, host names of addresses, and the symbol engine over the shipped `dbghelp.dll` |
| [`src/history/`](src/history/README.md) | Counter rings and the ambient refresh |
| [`src/capture/`](src/capture/README.md) | The activity capture's sessions, the open files and keys at the start, the event decoders, the bounded queues with their loss accounting, the merge, the store, the CSV export and the capture file format |
| [`src/services/`](src/services/README.md) | Asynchronous adapters from controllers to components, with the busy guard and its coverage table |
| [`src/controllers/`](src/controllers/README.md) | Controllers with their generations, enablement tables and busy counts |
| [`src/cli/`](src/cli/README.md) | The console presentation of `qi.exe` |
| [`src/ui/`](src/ui/README.md) | The Win32 views of `qinternals.exe`: main window, Processes, Handles, Modules and Network tabs, theme, icons, dispatcher, modal dialogs |
| [`src/ui_native/`](src/ui_native/README.md) | The undocumented UI interfaces that dark mode and the row descriptions use |
| `src/ui_thread_bans/` | A header force-included into UI and controller sources, where the blocking Win32 calls it lists fail to compile |
| `cmake/` | Target helpers, the MVC dependency check, and compiler and linker flags |
| `scripts/` | The gate and its checks, formatting and icon rendering |
| `.semgrep/` | Semgrep rules, each with its test file |
| `fuzz/` | libFuzzer targets, one directory each |
| `test/support/` | Shared test helpers |
| `test/planted/` | Planted violations, one per check, built and scanned only by the gate |
| `test/fixtures/` | Byte-exact test inputs |
| `assets/icons/` | Application, UI and handle type icons: SVG sources and rendered `.ico` files |
| `third_party/` | WIL and GoogleTest at pinned releases (`VERSIONS.txt`); the pins and license terms of the symbol DLLs (`symbol_dlls/`) |

## Documents

| Document | Covers |
|---|---|
| [`docs/building.md`](docs/building.md) | Requirements, presets, test lanes and the gate |
| [`docs/ci.md`](docs/ci.md) | CI jobs, runners, coverage and reruns |
| [`SECURITY.md`](SECURITY.md) | How to report a vulnerability privately, and the supported versions |
| [`LICENSE`](LICENSE) | The Apache License 2.0 |
| [`NOTICE`](NOTICE) | Copyright and licenses of third-party components |
