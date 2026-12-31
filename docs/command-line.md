# Command line

The commands, options, output and exit codes of `qi.exe`, the QInternals command-line program. The
[README](../README.md) gives an overview, and the [user guide](user-guide.md) describes the window.

- [Usage](#usage)
- [qi handles](#qi-handles)
- [qi modules](#qi-modules)
- [qi network](#qi-network)
- [qi capture](#qi-capture)
- [Capture files](#capture-files)
- [CSV output](#csv-output)
- [Characters that do not show](#characters-that-do-not-show)
- [Exit status](#exit-status)

## Usage

```text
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
| `-l` | Also writes the debug log file, in the `logs` folder of the [settings folder](user-guide.md#settings-folder) |

## qi handles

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
| `-v` | CSV with a header line, as `handle.exe -v` ([CSV output](#csv-output)) |

Each row shows the process, PID, type, handle value and name. A handle whose name cannot be read
shows the reason: pending synchronous I/O, a protected process, access denied, a process that
exited, or a handle closed since the handle list was read.

If the handles found take more than 1 GiB of memory, the search stops with an error. Search by
process or type instead.

## qi modules

`qi modules` lists the images and mapped data views of each process whose path contains
`<pattern>`. `-p`, `-r`, `--`, `-n` and `-v` work as for [`qi handles`](#qi-handles).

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

### Signatures and versions

These options add the signature and version of each row's file:

| Option | Effect |
|---|---|
| `-s` | Adds the file's verdict, signer, company, description and file version after each row, separated by `\|` |
| `-u` | As `-s`, but lists only the rows that are not plain `verified`. Rows with an unknown revocation status and rows without a file stay; a `verified` row with `(image not compared: ...)` does not |
| `-c` | With `-s` or `-u`: uses only the revocation data in the Windows cache and contacts no certificate server. Without `-s` or `-u`, it has no effect |

- The rows print once every file is checked.
- A `|` in a path or in one of the added texts prints as `U+FFFD`.
- With `-v`, `-s` adds six CSV columns. The last is the mapped file where the row's path names a
  different file.
- A version that cannot be read prints as empty columns, as for a file without one.
- Files on a network share are checked too.
- Four checks run at once, and Ctrl+C ends the run at any time.

The verdicts are listed in [Signature verdicts](user-guide.md#signature-verdicts).

For example, to list the modules of the processes whose name starts with `explorer` that are not
plain `verified`, without contacting certificate servers:

```text
qi modules -u -c -p explorer
```

Without `-c`, Windows contacts certificate servers
([Check signatures offline](user-guide.md#check-signatures-offline)). A server that does not answer
can hold one check for 40 s or more.

## qi network

`qi network` lists every TCP and UDP endpoint, IPv4 and IPv6, with its process.

| Option | Effect |
|---|---|
| `-p <pid or name>` | One process, as for `qi handles` |
| `-n` | Numeric addresses and ports; no name lookup |
| `-v` | CSV with a header line ([CSV output](#csv-output)) |

A text row shows the process, PID, protocol (`TCP`, `TCP6`, `UDP`, `UDP6`), local and remote end,
state and service. An IPv6 address shows in brackets. The host name of a remote address follows it in
parentheses, for example `198.51.100.7:https (mock.test)`.

The CSV puts each port in its own column, in decimal, and adds the socket's creation time in UTC. Its
last column, **Remote name**, has the host name.

- The process column reads `(no process)` for PID 0, which a connection in `TIME_WAIT` has, and
  `(exited)` for a socket whose process has ended.
- The service column shows the owner Windows reports for the socket: the service name for a
  service in a shared `svchost.exe`, and the file name for any other process.
- A port shows its name from the local services file where one is listed, which sends nothing, and
  otherwise its number.
- `qi network` reads the endpoint tables once and does not count bytes.

### Host names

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
- The rows print once every lookup has answered, or 5 s after the lookups start. An address without
  an answer by then prints without a name. Four lookups run at once.

Whoever controls an address's reverse DNS zone, or a computer of your network that answers for
itself, chooses the host name, so the name proves nothing. An answer that is an address, or has
characters a host name cannot have, is not shown. A computer of your network can have letters and
digits of any language in its name.

## qi capture

`qi capture` records the file, registry, process and network activity of every process until you
stop it. Recording needs administrator rights. `qi capture` prints its messages to stderr.

### Record activity to a file

**Caution:** Closing the console window, signing out or shutting down Windows ends the recording
without writing the file. After a sign-out, Windows can continue to record in the background. To stop
it, run `qi --version` as administrator.

1. Open Command Prompt or PowerShell with **Run as administrator**.
2. Run `qi capture -o <file>`, for example `qi capture -o C:\Captures\mock.csv`. The end of the name
   sets the format: `.csv` for a CSV file, `.qic` for a [capture file](#capture-files). For a large
   recording, choose `.qic` ([Disk space](#disk-space)).
3. Wait for `Recording. Press Ctrl+C to stop.` Activity before this line is not recorded.
4. Perform the actions to record.
5. Press Ctrl+C once. `qi` stops recording, prints the number of events and writes the file. Press
   Ctrl+C again only to cancel: no file is then written.

The file is complete when `qi` prints the number of rows written. At the end, stderr reports the
events lost and whether the last events are missing.

### Capture options

| Option | Effect |
|---|---|
| `-o <file>` | Writes the events to this file, replacing an existing one. The name must end in `.csv` or `.qic`; with `--load`, in `.csv`. Without `-o`, `qi` prints only the counts |
| `--seconds <n>` | Stops after `n` seconds of recording, a whole number from 1; Ctrl+C stops sooner |
| `--costly` | Also records volume queries and device control requests, which adds many events. Where Windows does not allow it, stderr reports the reason and the rest is recorded |
| `--no-stacks` | Records no call stacks. The file is smaller and has no **Stack** column |
| `--load <file.qic>` | Reads a capture file instead of recording. Use it alone or with `-o`, not with the other options |

Recording does not start when the existing file is read-only or open in another program.

### Who can open the file

The events of a recording are those of every user of the computer. A new CSV or capture file can
therefore be opened only by you, by administrators and by Windows itself, whatever the folder allows.

- When the file replaces one that admits fewer of these accounts and that you can read, it keeps that
  file's permissions.
- To give the file to another user, copy it or change its permissions.
- A drive without file permissions, such as a FAT32 or exFAT USB stick, does not restrict who can open
  it.

### File names and temporary files

While `qi` records, the folder holds an empty file such as `mock.csv.1a2b3c4d.tmp`, and the folder
cannot be renamed. `qi` writes the events to this file at the end and then gives it the name you gave.

| Condition | Result | Action |
|---|---|---|
| You open the existing file in another program while `qi` records | `qi` cannot replace it. The file stays as it was, and `qi` writes the events to a new file in the same folder and prints its name, for example `mock (2).csv`. The exit code is 0 | None |
| The drive or the server was disconnected while `qi` recorded | After the drive or the server is connected again, `qi` writes a new file with the name you gave. The empty `.tmp` file can stay in the folder | Connect it again before you stop the recording. You can delete the `.tmp` file |
| Another program, for example a virus scanner, has the new file open when `qi` completes it, and does not close it within 5 seconds | The new file is complete but keeps its temporary name, which `qi` prints. The exit code is 0 | When no other program uses the file, rename it |
| `qi` cannot replace the existing file and cannot use a name from `mock (2).csv` to `mock (999).csv` | As in the row above | As in the row above |
| Windows ends `qi` while it records or writes the file, or another program has the new file open when you cancel | A file with the name of yours and an ending such as `.1a2b3c4d.tmp` can stay in the same folder | Delete it, unless `qi` reported that it is complete |
| You cancel just as `qi` completes the file | `qi` can report that the file was not written although it was | Check the folder for the file and for a new one such as `mock (2).csv` |

### Disk space

A CSV file can be much larger than a capture file of the same events.

- A new recording has no size limit: `qi` writes until the disk is full or the file has the largest
  size the disk allows, which is 4 GB on a FAT32 disk. The recording is then lost. For a large
  recording, choose `.qic` and convert it when there is enough space.
- When `qi capture --load` writes a CSV file over 256 MB, it leaves 1 GB of the disk free, or 5% of a
  disk smaller than 20 GB. If the file does not fit, `qi` prints the sizes, deletes what it wrote and
  leaves an existing file as it was. The exit code is 1.

### Columns of the CSV file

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

### Missing values and events

- `(not captured)` stands for a value Windows did not report.
- A registry path that starts with `(not captured)\` lacks its first part. Some keys that were open
  before the recording started and some keys of programs in a Windows container have such a path.
- A command line that ends in `(cut short)` lacks its end.
- A row with only a time and a **Detail** such as `12 events dropped (buffer full)` marks a gap in
  the recording.
- When memory use reaches its limit, `qi` discards the oldest events and reports how many.

## Capture files

A capture file (`.qic`) contains all events that `qi` kept, compressed. Use it with the version of
QInternals that saved it: a later version may not open it. `qi` does not read a file that is damaged,
incomplete or saved in the format of another version of QInternals. It prints the reason, and the
exit code is 1.

### Convert a capture file to CSV

To keep a recording, convert it to CSV. You can convert it on any PC, and administrator rights are not
needed. In a terminal that has them, `qi` prints a line that says so.

1. Run `qi capture --load <file.qic> -o <file.csv>`, for example
   `qi capture --load C:\Captures\mock.qic -o C:\Captures\mock.csv`.
2. Wait until `qi` prints the number of rows written.

Without `-o`, `qi` prints only the counts of the recording.

The CSV file is the same as one written directly after the recording. It has the drive letters and
the UTC offset of the PC that recorded, also when you convert it on another PC.

### Before you share a capture file

A capture file contains more than the CSV file:

- the command line of every process that has an event, also of one started before the recording. A
  command line can contain a password
- the full path of each program, and of each DLL in a stack. A path can contain a user name
- the Windows version and the UTC offset of the PC
- the security identifier (SID) of the user who recorded, when a recorded registry path contains it

## CSV output

The names, paths and command lines in a CSV file are exact. Only a `'` is added where a spreadsheet
could otherwise run a text as a formula:

- before `=`, `+`, `-` or `@`, also in their full-width forms, at the start of a field and after a
  semicolon, tab or line break in it;
- before a tab or line break at the start of a field.

This protects a spreadsheet that splits the file at commas, semicolons or tabs. One set to split at
another character can still read part of a field as a formula: import the columns as text there.

## Characters that do not show

The window, the terminal and the log show each character that has no sign of its own, or that changes
the direction of the text around it, as `U+FFFD` (a question mark in a diamond in most fonts). A
program can use such characters to make its name look like another one. Text in every language, emoji
and combining characters are shown as they are.

- A CSV file or a capture file keeps the characters, and so does CSV that you send to a file or
  another program. CSV printed in a terminal has the marks.
- Text copied from the window keeps the characters.

## Exit status

| Command | Exit code | Meaning |
|---|---|---|
| Any | 2 | The command line, or the pattern of a search, was rejected; the reason is on stderr |
| `qi handles`, `qi modules` | 0 | The search completed |
| `qi handles`, `qi modules` | 1 | The search failed, writing the output failed, or Ctrl+C stopped the search |
| `qi network` | 0 | Every endpoint table was read |
| `qi network` | 1 | An endpoint table could not be read (stderr names it after the rows), the list failed, writing the output failed, or Ctrl+C stopped the run |
| `qi capture` | 0 | The recording ended, or the capture file was read, and the file, if requested, was written. Check stderr for lost or missing events and for the file's name if it is not the one you gave |
| `qi capture` | 1 | The recording could not start, for example without administrator rights; the capture file could not be read; the file could not be written; or the command was canceled |
| `qi capture` | 0xC000013A | The console window was closed. Windows sets this code |
