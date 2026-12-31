# Tests

What the tests of [`native`](../README.md) guard, their fixtures and the lane for other
Windows builds.

The executables and their lanes are in [the README](../README.md#tests).

The executable is `qi_native_test` where the row names no other.

| Area | Guards |
|---|---|
| Owners, token state, threads, text, console, stack capture | Each helper's contract; a scope restores the state it found |
| `KitsFeedbackTest`, `LocalMachineRedirectTest`, `CallHidingFeedbackTest` | The feedback setting in a private hive, and the redirect on during the DbgHelp call alone |
| `SymbolMessagesTest` | Each length and enumeration out of range, and both fuzz corpora |
| `SymbolHelperTest`; `ShieldAdminTest` (`qi_native_admin_test`) | The helper's token, environment and command line; lookups; a crash and a request out of range; the rights it has over the process that started it, one by one |
| `SymbolHelperStartTest`; `SymbolHelperAdminTest` (`qi_native_admin_test`) | Each limit of a running helper, read back from Windows: policies, job, token, handles, and who may open an elevated run's helper |
| `SymbolHelperReplyTest` | A child that answers wrong, late, partly or not at all, and the one end each gives |
| `ImageOriginTest` | Which images count as the system's: path, owner, links, and no word of the environment. `ImageOriginAdminTest`: the folder's owner and access list |
| `SymbolSessionTest` | Only the pinned DLLs load, with others planted beside the program and on `PATH`; the feedback setting hidden from the DLL and from nothing else |
| `PinnedFileTest`, `OpenFileTest`, `HeldNamesTest`, `FoldersTest`, `ListDirectoryTest`, `EmptyFolderTest`, Files | What an open, a held file or a held folder refuses: links, second hard links, a rename, a delete, a pipe server that would act as this program; each end of a replace |
| `PrivateFolderTest`, `InheritedSecurityTest` | Who may write in a private folder, and what an elevated run creates in one of another account |
| `FileIdentityTest`, `DevicesTest` | A file's identity, on a FAT32 volume too |
| `SignaturesTest`, `CatalogSearchTest`, `DecidingSignatureTest`, `SignatureChainTest`; `SignaturesOnlineTest` (`online`) | Cache only: signed, changed and unsigned files, which catalog decides, and a root the machine does not trust. Online: the revocation status of the shipped `dbghelp.dll` |
| `EndpointsTest`, `EndpointDecodersTest`, `ReverseNameTest`, `DnsNameTest`; `DnsNamesOnlineTest` (`online`) | Loopback sockets in the tables, cut replies refused, and the DNS query |
| `EtwCallsTest`, `EtwStackTest` | What a consumer asks of Windows, and an event's stack |
| Processes, services, handles, `DiskCountersTest` | Queries against documented calls on this process and system |
| Layout readers, `LoaderWalkTest`, `SystemInformationTest`, `FuzzCorpusTest` | Cut and malformed replies and loader lists refused, each `LoaderWalkEnd`, and the `loader_walk` and `process_params` seeds |
| `native-access` tests | On the running build: every layout row and probe against a live process, a planted wrong offset refused, the loader lists and regions of this process and of a WOW64 child, the suspended state and the process flags; the probe report is printed |
| `qi_native_admin_test` | `SeDebugPrivilege`, ETW session stop, a file symbolic link refused, what `CreateOwnerOnly` sets, and the drivers' bases. `FatVolumeTest` makes a FAT32 VHD with diskpart; `InheritedSecurityAdminTest` uses a folder of Administrators and SYSTEM |

`qi_native_testing` (`testing/include`, sources in `src/testing`) holds the test fixtures: loopback
sockets, a thread's processor time, this process's physical memory, and the module fixtures, which
load the DLLs `qi_add_test_dll` builds (`test/support/modules`) and can unlink an entry of a loader
list.

A row test skips on a build outside its range, and the WOW64 tests skip where WOW64 is not
installed. Each handle-count assertion follows a first run of the same calls, which opens handles
later runs reuse (process creation does). The default test presets leave out the `admin` label;
`scripts\gate.ps1` runs it in its `admin` step.

`scripts\native-lane.ps1` runs `qi_native_native_access_test`, `qi_native_admin_test` and
[etw](../../etw/README.md#testing)'s `ClassicLayoutsAdminTest` on the builds other than the
development host's: it builds one Hyper-V VM (19045, 20348 or 26100) from installation media, runs
the executables elevated and the probe test as a standard user, copies the output out, and deletes
the VM and its disk.
