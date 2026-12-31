# names

Handle names: the object type table, a name for each handle of a handle snapshot, and the reason
when a name cannot be read. A core library over `native` and `workers`; every Windows call is in
`native` (`handles.h`). The `names_model` library (`model/include`) holds `HandleName` and
`NameReason`, which controllers and views read through `services`.

## Sources

Each undocumented interface sits behind a seam with one implementation per case, chosen once from
the probe report by `ChooseNameSources`. An `Unavailable` source answers every call with
`NameReason::kUnavailable` and the probe's reason (`TypeSource` fails with `ERROR_NOT_SUPPORTED`).

| Seam | Implementations | Probe |
|---|---|---|
| `TypeSource` | `NtTypeSource` (`NtQueryObject(ObjectTypesInformation)`), `UnavailableTypeSource` | `kObjectTypesProbe` |
| `NameQuery` | `TerminableNameQuery` (`NtQueryObject(ObjectNameInformation)` on the terminable worker), `UnavailableNameQuery` | `kObjectNameProbe` |
| `ObjectNameCall`, held by `TerminableNameQuery` | `NtObjectNameCall` (`native::ObjectNameQuery`); tests inject a refusal | `kObjectNameProbe` |
| `DeviceNameFallback`, held by `TerminableNameQuery` | `NtDeviceNameFallback` (`NtQueryInformationFile(FileVolumeNameInformation)`), `UnavailableDeviceNameFallback` | `kVolumeNameProbe` |
| `KeyNameQuery` | `NtKeyNameQuery` (`NtQueryKey(KeyNameInformation)`), `UnavailableKeyNameQuery` | `kKeyNameProbe` |

## Name resolver

`NameResolver` names the handles of one snapshot, on one thread at a time. It reads the type table
at construction; a failed read leaves every type unknown, and those handles go through the
`NameQuery`. For each handle it:

1. refuses a holder the snapshot's process list lacked, as exited, without an open (its PID may
   be reused); otherwise opens it once with `PROCESS_DUP_HANDLE` and refuses the open, as exited,
   when its create time differs from the list's. A list without create times (Toolhelp32) gives
   nothing to compare, and the open stands;
2. duplicates the handle into this process with the access its type needs;
3. compares the object's type name (`NtQueryObject(ObjectTypeInformation)`, which takes no
   file-object lock) with the snapshot's, and gives a mismatch `kHandleClosed`: the holder closed
   the handle and an object of another type took the value. The check is the type only, not the
   object address: a reuse by an object of the same type passes and is named. `ResolveHeld` returns
   the duplicate too, so that a caller can look up the address of the object that was named;
4. names it by type:

| Type | Name | Duplicate access |
|---|---|---|
| Key | Full NT name, `\REGISTRY\MACHINE\...` | The source handle's own |
| Process | `image(pid)`, the image name from the snapshot's process list | `PROCESS_QUERY_LIMITED_INFORMATION` |
| Thread | `image(pid): tid` | `THREAD_QUERY_LIMITED_INFORMATION` |
| Token | `DOMAIN\user:<logon id>` in hexadecimal; the SID when the account lookup fails or the search stops first | `TOKEN_QUERY` |
| File | NT name; the device name when the driver refuses the name query ([below](#device-names)) | 0 |
| Any other | NT name; empty for an unnamed object | 0 |

A token's account comes from the `AccountNameOf` the caller passes. `LookupAccountSidW` can wait
on a domain controller past the shutdown's join bound and cannot be canceled, so `services` looks
names up on an abandonable thread, `qi-token-sid`, and the resolver waits for one until its stop
token is requested ([services README](../services/README.md#handleservice)).

### Blocking name queries

`NtQueryObject(ObjectNameInformation)` on a file object with pending synchronous I/O (a synchronous
pipe read, a synchronous directory change wait) blocks until the I/O completes. Every
`ObjectNameInformation` call therefore runs on `qi-names`, a `workers::TerminableWorker`: the call
enters `InCall::Run` around the name query and its device-name fallback, into buffers
`native::ObjectNameQuery` and `native::DeviceNameQuery` allocated for the longest name, so the
region allocates nothing and takes no lock. 250 ms (or the shorter deadline given
to `ChooseNameSources`: 50 ms for the open files of a capture's start) after the worker
signals that it is inside the call, the caller ends the thread with `TerminateThread`, a replacement
starts, and the handle's reason is `kPendingIo`. The resolver remembers the object: its other handles
get that reason without a query. A thread still in the kernel can write to the buffers: the worker
keeps them until it has ended, and the next query gets new ones. A worker that has not signaled is
never ended ([workers README](../workers/README.md#terminable-worker)). Key names do not block and
are read on the calling thread.

### Device names

A driver can refuse `NtQueryObject(ObjectNameInformation)` on a file object: on 26300 a handle on
the named-pipe device failed with `STATUS_OBJECT_PATH_INVALID` and one on `\Device\SstpDrv` with
`STATUS_NOT_SUPPORTED` (Observed). On those statuses and on `STATUS_OBJECT_NAME_INVALID` and
`STATUS_INVALID_DEVICE_REQUEST` (assumed refusals, not observed), the same region calls
`NtQueryInformationFile(FileVolumeNameInformation)`, and the device name it returns
(`\Device\NamedPipe`) is the handle's name. When that call fails, or its probe did, the name
query's `kFailed` stands. A handle opened as `\\.\pipe\` is named `\Device\NamedPipe\` by the name
query itself (26100, hosted runner); how the refused 26300 handles were opened is not yet checked.

### Reasons

| `NameReason` | Cause |
|---|---|
| `kPendingIo` | The name query of this handle, or of another handle to its object, ran past the deadline |
| `kProtected` | The holder refuses `PROCESS_DUP_HANDLE` and reports a protection level |
| `kAccessDenied` | The holder refuses the open, or the duplicate is refused |
| `kUnavailable` | The interface's probe failed; `detail` holds its reason |
| `kProcessExited` | The holder's PID has no process, names a newer one, was missing from the snapshot's process list, or the holder exited before the duplicate |
| `kHandleClosed` | `DuplicateHandle` reports `ERROR_INVALID_HANDLE`, or the object's type differs from the snapshot's: the holder closed the handle after the snapshot |
| `kNotDuplicable` | `DuplicateHandle` reports `ERROR_NOT_SUPPORTED` (EtwRegistration) |
| `kFailed` | Any other error; `detail` holds it |

An exited process can stay in the process list while its object lives, and its open succeeds: a
duplicate refused after the exit reads as `kProcessExited` from the exit time on the open handle.

## Testing

| Test | Covers |
|---|---|
| `TypeTableTest` | Names by index, unknown indexes, the sorted list |
| `NameResolverTest` | This process's own File, Key, Process, Thread, Token and named Section handles by their exact names; the pipe root (`\\.\pipe\`) by its object name; an unnamed event; the exited (create time differs, PID missing from the list, holder gone), a Toolhelp32 row without a create time still named, closed (no handle at the value, another type at it), protected (`csrss.exe`), canceled and unavailable reasons |
| `NameSourcesTest` | With a refusal injected through `ObjectNameCall`: the pipe root and `NUL` named by their devices, exact; the name query's error kept for a non-file handle and without the device-name source; no device query after a failure that is not a refusal |
| `BlockingTest` (`admin`) | A pending synchronous pipe read and directory change wait give `kPendingIo`; 300 terminations leave the thread and handle counts flat; a shutdown started once the call is inside the query (`TerminableWorker::in_call`) ends within the join bound plus the deadline, logs the abandoned call and starts no replacement; another handle to a pending object is not queried |

`BlockingTest` holds the blocking I/O on a fixture thread of the test's own `Workers`; the shutdown
case makes it `DedicatedAbandonable`, so the join does not wait on its read.
