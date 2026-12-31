# names

Handle names: the object type table, a name for each handle of a handle snapshot, and the reason
when a name cannot be read. A core library over `native` and `workers`; every Windows call is in
`native` (`handles.h`). The `names_model` library (`model/include`) holds `HandleName` and
`NameReason`, which controllers and views read through `services`.

## Sources

Each undocumented interface sits behind a seam (`name_sources.h`) with one implementation per case,
chosen once from the probe report by `ChooseNameSources`. An `Unavailable` source answers every call
with `NameReason::kUnavailable` and the probe's reason (`TypeSource` fails with
`ERROR_NOT_SUPPORTED`).

## Name resolver

`NameResolver` names the handles of one snapshot, on one thread at a time. It reads the type table
at construction; a failed read leaves every type unknown, and those handles go through the
`NameQuery`. For each handle it:

1. refuses a holder the snapshot's process list lacked, as exited, without an open (its PID may be
   reused); otherwise opens it once with `PROCESS_DUP_HANDLE` and refuses it when its create time
   differs from the list's. A list without create times (Toolhelp32) gives nothing to compare, and
   the open stands;
2. duplicates the handle into this process with the access its type needs;
3. compares the object's type name with the snapshot's, and gives a mismatch `kHandleClosed`: the
   holder closed the handle and an object of another type took the value. A reuse by an object of
   the same type passes and is named; `ResolveHeld` returns the duplicate too, so that a caller can
   look up the address of the object that was named;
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

A token's account comes from the `AccountNameOf` the caller passes. The lookup can wait on a domain
controller and cannot be canceled, so it must run on an abandonable thread; the resolver waits for
it until its stop token is requested ([services README](../services/README.md#handleservice)).

### Blocking name queries

`NtQueryObject(ObjectNameInformation)` on a file object with pending synchronous I/O blocks until
the I/O completes. Every such call therefore runs on `qi-names`, a `workers::TerminableWorker`,
inside `InCall::Run`, into buffers allocated before it: the region must allocate nothing and take no
lock. 250 ms (50 ms for the open files of a capture's start) after the worker signals that it is
inside the call, the caller ends the thread with `TerminateThread`, a replacement starts, and the
reason of each handle to that object is `kPendingIo`. A thread still in the kernel can write to the
buffers: the worker keeps them until it has ended. A worker that has not signaled is never ended
([workers README](../workers/README.md#terminable-worker)). Key names do not block and are read on
the calling thread.

### Device names

A driver can refuse the object name query on a file object, as that of the named-pipe device does on
some handles. The same region then calls `NtQueryInformationFile(FileVolumeNameInformation)`, and
the device name it returns (`\Device\NamedPipe`) is the handle's name.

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

## Testing

| Test | Covers |
|---|---|
| `TypeTableTest`, `NameResolverTest` | This process's own handles by their exact names, and each reason |
| `NameSourcesTest` | The device-name fallback, with a refusal injected through `ObjectNameCall` |
| `BlockingTest` (`admin`) | Pending synchronous I/O gives `kPendingIo`; 300 terminations leave the thread and handle counts flat; a shutdown during a query ends within its bound |
