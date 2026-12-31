# Tests

What the tests of [`native`](../README.md) guard, their fixtures and the lane for other
Windows builds.

The executables and their lanes are in [the README](../README.md#tests).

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
| System totals | `DiskCounters` and `ReadAdapters` on this system through the `snapshot` sources (`SystemTotalsLiveTest` in [`src/snapshot`](../../snapshot/README.md)) |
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
[etw](../../etw/README.md#testing)'s `ClassicLayoutsAdminTest` on the builds other than the
development host's: it builds one Hyper-V VM (19045, 20348 or 26100) from installation media, runs
the executables elevated and the probe test as a standard user, copies the output out, and deletes
the VM and its disk.
