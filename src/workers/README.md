# workers

`Workers` owns every thread QInternals starts: the CPU and I/O pools, dedicated threads, the
terminable workers and the timer thread. It runs every task inside the task wrapper, cancels
through `std::stop_token`, and runs the ordered shutdown that is each program's only stop path.
`Dispatcher` and `Generation` carry results back to the controller thread; `DispatchWatchdog`
reports a dispatcher thread that stalls. Semgrep rule `threads-through-workers` fails a thread,
`std::async`, parallel algorithm or thread-pool call anywhere outside `src/workers`.

## Public interface

| Header | Contents |
|---|---|
| `workers.h` | `Workers`, `Config`, `Pool`, `Priority`, `AtStop`, `TimerHandle` |
| `operation.h` | `OperationHandle`, `OperationStatus` |
| `terminable.h` | `TerminableWorker`, `InCall`, `Steps`, `CallOutcome` |
| `process_reads.h` | `ProcessReads`, `BoundedProcessReads`, `DirectProcessReads`, `WasGivenUp` |
| `shutdown.h` | `Trigger`, `TriggerFor`, `Phase`, `kShutdownIncompleteExitCode` |
| `dispatcher.h` | `Dispatcher`, `TaskName` |
| `console_dispatcher.h` | `ConsoleDispatcher`, the dispatcher of `qi.exe` |
| `generation.h` | `Generation` |
| `dispatch_watchdog.h` | `DispatchWatchdog`, `WatchdogConfig` |

`Workers` logs to the `qi::LogSink` (`qi/common/log_sink.h`) the program passes it, the program's
`log::Log`, under the component name `workers`.

## Threads

| Thread | Started by | Ends |
|---|---|---|
| `qi-cpu-<n>` | `Submit(Pool::kCpu)`, up to `Config::cpu_threads` (default the logical processor count) | Shutdown step 2 |
| `qi-io-<n>` | `Submit(Pool::kIo)`, up to `Config::io_threads` (default 4) | Shutdown step 2 |
| `qi-<role>` | `Dedicated(role)`, for a loop that blocks: the ETW consumers `qi-etw-<kind>` in `ProcessTrace` (`etw`): `qi-etw-network` and `qi-etw-disk` (`services`), `qi-etw-manifest`, `qi-etw-kernel` and `qi-etw-keys` (`capture`), `qi-etw-rundown` (`snapshot`, through `etw`); the capture's `qi-capture-merge` and `qi-capture-flush`; the wait for an Explorer call `qi-open-<what>` (`services`) | Its task returns |
| `qi-<role>` | `DedicatedUntilRelease(role)`, for a thread the other shutdown steps log through: the log writer `qi-log` | [After step 5](#after-step-5) |
| `qi-<role>` | `DedicatedAbandonable(role)`, for a call that can block past the join bound and must not be terminated: the account-name lookups `qi-sid` (`history`) and `qi-token-sid` (`services`, the handle search's token names), the administrator prompt `qi-elevate` and the launcher calls `qi-launch` (both `services`), the signature checks `qi-verify-<n>`, up to 4, and the address-name lookups `qi-dns-<n>`, up to 4 (both `enrich`) | [After step 5](#after-step-5), or with the process |
| `qi-<role>` | `AddReleaseWork(role)`, at shutdown step 5 only: the last settings save `qi-settings-exit` and the delete of a capture file not written `qi-capture-file` (both `services`) | [Release work](#release-work), or with the process |
| `qi-<role>` | `Terminable(role)`, for a call that can block without end: the name queries `qi-names` and `qi-capture-names` (`services`), the reads of other processes' memory `qi-process-reads` (`apps`) and `qi-capture-reads` (`services`) | Shutdown step 2, or `TerminateThread` at its deadline |
| `qi-timer` | The first `Every` | Shutdown step 1 |
| `qi-watchdog` | `DispatchWatchdog`, in `qinternals.exe` under `-d debug` or finer | Shutdown step 2 |

A pool starts a thread when its queued tasks outnumber its idle and starting threads, up to its
size. A thread whose task returned is joined only once its handle is signaled: a join that waits on
`DLL_THREAD_DETACH` can wait on the loader lock, and `Submit` can run on the UI thread. Each thread
names itself with `SetThreadDescription`; threads that libraries start (COM, Winsock,
`WinVerifyTrust`, the console control handler) carry no `qi-` name.

## Tasks

`Submit`, `Dedicated`, `DedicatedUntilRelease`, `DedicatedAbandonable` and `Every` take a task
called with a `std::stop_token`. The token stops on `OperationHandle::Cancel` and on shutdown step 2
(after step 5 for `DedicatedUntilRelease` and `DedicatedAbandonable`; never for a pool task
submitted with `AtStop::kRun`, the settings save). A task must check it at a bounded interval. The
task wrapper sets the `OperationStatus`:

| Status | When |
|---|---|
| `kCanceled` | A stop was requested before the task started (it never runs, except a `DedicatedUntilRelease` task, which runs with its token stopped), or before it returned |
| `kSucceeded` | The task returned |
| `kFailed` | The task threw: the exception text is in `failure()` and logged at ERROR. The thread keeps running |
| `kRefused` | Submitted after the shutdown began |

`Priority::kLazy` runs an I/O-pool task in `THREAD_MODE_BACKGROUND_BEGIN`, ended by the wrapper. Such
a thread has priority 4 and gets little processor time while other processes use every processor, so
the shutdown's joins raise the threads they wait for to normal priority
(`native::RaiseToNormalPriority`):

- first when the wait begins, after the stop request, then every 50 ms: a task can enter background
  mode after a raise;
- not the `DedicatedAbandonable` threads, which no join has to see end;
- without the registry's lock, which a thread in background mode can hold;
- a raise that fails is one DEBUG line a thread and changes nothing else.

An `AtStop::kRun` task that starts after the stop does not enter background mode.
`Every` skips a period while the previous run is queued or running.

The pool queues and the `ConsoleDispatcher` queue have no bound: `Config` limits threads only, so a
caller that submits without end must limit itself.

`OperationHandle` has no wait: a result reaches the controller thread only through its
`Dispatcher`. `Dispatcher::Post` takes a `TaskName`, a string literal naming the task;
`Win32Dispatcher` times the task under it, and `ConsoleDispatcher` ignores it. A controller takes a `Generation` value when it starts an operation and applies a
dispatched result only while that value is current.

`DispatchWatchdog` posts a probe (`watchdog probe`) through a `Dispatcher` every 250 ms from `qi-watchdog`, one at a
time. A probe still queued after 100 ms is a stall: the watchdog captures the stack of the thread
that drains the dispatcher while it is stalled ([Survivor stacks](#survivor-stacks)) and logs it at
WARN, then logs the delay when the probe runs.

## Terminable worker

`TerminableWorker::Call` runs a blocking call that cannot be canceled (`NtQueryObject` on a handle
with pending synchronous I/O) on a dedicated thread. The call wraps the system call alone in
`InCall::Run`; what it wraps must not throw, allocate or take a lock. `Run` runs at most once per
call, since the deadline is armed once: a second `Run` does not run and fails the call.

The deadline (default 250 ms; a call can shorten its own) starts when the call enters `InCall::Run`.
Past it the thread is ended with `TerminateThread`, a replacement thread starts, INFO is logged and
the call returns `kAbandoned`. The wait for the thread's end is 250 ms: a thread inside a kernel
call that does not return runs on until it does, outside the join, and the worker keeps what the
call writes to (`written`) until then. At 256 such threads no replacement starts, and each later
call is `kRefused` until one has ended. A worker destroyed before such a thread ends does not free
what it writes to. A call that has not entered is never ended, however long it
runs: a thread in start-up or outside the call can hold the loader or heap lock, and ending it hangs
every later thread start in the loader.

`Run` enters and leaves with a compare-and-swap on the call state, and the caller ends the thread
only after winning that swap. A thread that leaves after the caller won parks in `Leave` until it is
ended, so it is never ended holding a lock. The entered and done signals are kernel events:
`SetEvent` is one system call, so a thread ended inside it holds no user-mode lock.

`CallSteps` runs a function that makes many system calls and allocates between them, such as a walk
of another process's memory. Each call goes through `Steps::Run`, which has the deadline for itself;
the thread is ended only inside one. What `Steps::Run` wraps has the same rules as above. A thread
ended there leaks what the function holds. After a stop, or 5 s of calls in all, `Steps::Run` makes
no more of them and fails, and the function returns. Calls run one at a time: a stop during the wait
for the call before gives `kStopped`.

### Reads of other processes

A read of another process's memory waits for a page as long as the page's provider does not answer:
a file on a server, or a page another program supplies. `ReadProcessMemory` and the command line
query of another process therefore run through a `ProcessReads`. `BoundedProcessReads` runs them on
a terminable thread with 1 s a system call (250 ms for the capture's command lines). A process whose
read was given up is not read again for 60 s, at most 1,024 processes at a time. Each read given up
is one INFO line with the count so far, `qi-process-reads: call abandoned after 1000 ms in its
blocking call (3 abandoned)`. `DirectProcessReads` runs them on the calling thread, for this process
and its own children. A failure for which `WasGivenUp` holds says
nothing about the memory: do not report it as a difference or an unreadable page.

## Shutdown

`Workers::Shutdown(trigger)` is the stop path for every trigger in `Trigger`. The first call logs
the trigger at INFO and runs:

| Step | `Workers` | Then the registered steps (`AddShutdownStep`) |
|---|---|---|
| 1 Stop new operations | Refuse submissions and new threads; stop the timer | `Phase::kStopNew`: disable commands, close dispatchers |
| 2 Cancel | Stop every token but the `DedicatedUntilRelease`, `DedicatedAbandonable` and `AtStop::kRun` ones; queued tasks end `kCanceled`, but for the `AtStop::kRun` ones, which run before the join ends | `Phase::kCancel`: close what a worker blocks on (an ETW trace, a pipe) |
| 3 Join | Wait on the handle of every thread but the `DedicatedUntilRelease` and `DedicatedAbandonable` ones, one bound for all: `Config::join_bound` (5 s); at most `Config::system_end_join_bound` (3 s) for a console close, logoff, system shutdown or `WM_ENDSESSION` | - |
| 4 Stop sessions | - | `Phase::kStopSessions` |
| 5 Release | Run the [release work](#release-work) | `Phase::kRelease`; the log, registered first, runs last |

Each step is logged at DEBUG. Registered steps of a phase run in reverse order of registration;
a step that throws is logged at ERROR and the shutdown continues. `phase_began` lets the steps of a
phase share one bound, as the session locks of step 4 do. A terminable call blocked at
shutdown is ended at its own deadline by the task waiting on it, and no replacement starts. The join
bound includes that deadline, so it must be shorter.

A later `Shutdown` call on the thread running the shutdown (from a registered step) returns at
once. A later call on another thread waits until the first has finished: a console handler and
`WM_ENDSESSION` return only then, since the system ends the process when they return. Any
`Shutdown` call on a `Workers` thread throws `std::logic_error`. Destroying `Workers` calls
`Shutdown(Trigger::kFatalError)`, which runs the shutdown or waits for one in progress.

### Release work

A step registered with `AddShutdownStep` runs on the shutdown's thread and must not touch a file: a
server or drive that does not answer would hold the exit. File work goes to `AddReleaseWork(role,
prepare)`. At the start of step 5 the shutdown calls each `prepare`, then runs all the work returned
at once, each on a thread of its own, and waits for all of it.

- The wait ends when the time of the join, 5 s or 3 s (step 3), has passed since the shutdown began.
- With release work registered, the join ends 300 ms before that time (`Config::release_work_least`),
  so that a thread that outlives it does not cost the last settings save. The work has these 300 ms
  also when the stack captures or step 4 took longer.
- Work still running is logged at INFO and left as an [abandonable thread](#abandonable-threads); the
  exit code is unchanged. The process exit ends it, so it must leave its files whole at any point, as
  a temporary file and a rename do.
- It must own what it uses, and log only to the `LogSink` it is given.

### After step 5

The shutdown stops the tokens of the two remaining groups in this order, and waits at most
`Config::release_bound` (500 ms) for each group. The first group's wait also ends with the time of the
release work:

| Order | Threads | One still running at the bound |
|---|---|---|
| 1 | `DedicatedAbandonable` | Logged at INFO, detached and left to end with the process; exit code unchanged |
| 2 | `DedicatedUntilRelease` | Logged at WARN; the process ends with exit code 70 |

### Abandonable threads

A `DedicatedAbandonable` thread left running is blocked in a call that cannot be canceled or safely
terminated: `LookupAccountSidW` waiting on a domain controller holds LSA RPC state, and
`ShellExecuteExW` waits for the answer to the administrator prompt, and the shell, `WinVerifyTrust`
and `GetNameInfoW` can wait on a computer that does not answer. `main` returns and the process
exit ends the thread.

The task must hold what it uses by `shared_ptr`. The thread holds the thread registry and a
forwarding log sink the same way, so the call returning during static destruction touches no freed
object. The shutdown detaches the forwarding sink once it has logged the INFO line: a later line,
such as the ERROR of a task that throws, is dropped, never written to the program's `LogSink`, which
`main` can have destroyed. A thread left running is the one kind of `qi-` thread a test sees after
`Workers` closes.

### Join expiry

The join waits on each thread's handle, not on its task returning: a thread past its task can still
be in `DLL_THREAD_DETACH`, blocked on the loader lock. When a `qi-` thread has not exited at the
bound, the shutdown:

1. logs WARN for each survivor with its name, its task and its stack;
2. runs steps 4 and 5;
3. waits for the two groups as [after step 5](#after-step-5), so the log writer writes what it can
   within 500 ms;
4. ends the process with `TerminateProcess` and `kShutdownIncompleteExitCode` (70).

A survivor is never joined. Returning from `main` would run static destructors and DLL detach while
the survivor holds state.

The bound is the sum: `Config::join_bound` (5 s, counted from the shutdown's start), the survivor
stack captures, step 4, the inline steps of step 5, and `Config::release_bound` (500 ms) for the log
writer. The release work and the abandonable threads get what is left of the join's time; the
release work adds up to 300 ms when the stack captures and step 4 took that. The code enforces
each part, not the total.

Where Windows can end the process, `Config::system_end_join_bound` (3 s) leaves 2 s for the stack
captures and step 4, whose wait for session calls in progress takes up to 1 s in all:

| Event | Time Windows gives (Documented, not measured) |
|---|---|
| `CTRL_CLOSE_EVENT` | About 5 s, then the process ends (`HandlerRoutine`) |
| `WM_ENDSESSION` | 5 s, then the user can continue the sign-out, which ends the process. A process without a visible window is ended without asking ("Shutdown Changes for Windows Vista") |

When one of them comes during a shutdown another trigger began, that shutdown keeps its own bound.
`CTRL_LOGOFF_EVENT` and `CTRL_SHUTDOWN_EVENT` reach services only (Documented, `HandlerRoutine`):
Windows ends an interactive `qi.exe` at logoff without an event.

### Survivor stacks

`native::StackWalker` reads the stack with the survivor suspended. Between `SuspendThread` and
`ResumeThread` it calls only `GetThreadContext` and `RtlVirtualUnwind`, into buffers allocated
beforehand, and the walk takes no lock: a suspended thread can hold the heap lock, and an allocation
would then deadlock. An exception during the walk (a stack or unwind data read that faults) ends it;
the WARN then ends with "stack cut short by exception 0x..." and its code. That exception's dispatch
runs on the capturing thread and can take the loader's function-table lock (assumed, not measured).

Each frame's function table entry comes from the module list (`native::ModuleMap`) read before the
suspend, searched by the capture itself; `RtlLookupFunctionEntry` is not used because it can take
the loader's function-table lock (assumed, not measured). The module list is read with
`K32EnumProcessModules`, assumed to read the loader list without the loader lock. Frames are logged
as `module+0xoffset`, or `0x<address>` outside the module list. The walk goes on past such a frame
only when it is the innermost, which it unwinds as a leaf.

The survivor WARN, the `DispatchWatchdog` stall and the test hang watchdog take their capture from
`native::MakeStackCapture`. In an x64 build on an ARM64 host it is `UnavailableStackCapture`, and
each prints its error in place of the frames: "stack capture unavailable under emulation; use the
ARM64 build" ([native README](../native/README.md#stack-capture)).

Of these assumptions, `StackCaptureLockTest` checks the module list's: it reads the list and
captures a thread that holds the loader lock. It also captures a thread that holds the heap lock (no
CRT allocation counted in Debug). The function-table lock is not tested. A capture that blocks fails
the test instead of hanging it.

## Testing

| Test | Covers |
|---|---|
| `WorkersTest` | Task running: thread names, the wrapper, cancellation, pool size, refusal after shutdown, the timer |
| `ThreadRegistryTest`, `ShutdownPriorityTest` | Over a counted raise: a join raises its threads before it waits and again while they run, not the abandonable ones, also while another thread holds the registry's lock; a failed raise is one DEBUG line; the first raise comes after the stop request |
| `TaskWrapperTest` | A task whose stop came first is skipped, or runs as a `DedicatedUntilRelease` task does |
| `PoolTest` | A task still queued at the stop runs only with `AtStop::kRun`, and not in background mode; a thread that cannot start neither runs a refused task later nor stops an `Every` entry |
| `TerminableTest` | A blocked call is abandoned and its thread replaced, and a call that has not entered is never ended; a call shortens its deadline and does not lengthen it. Under ASan, a genuine error in a reused stack range of a terminated thread can end as "CHECK failed: asan_thread.cpp:404" instead of a normal report; a call of many steps is ended inside one that blocks and not between them, and makes none after a stop or its time; a thread whose end does not come within the bound is left, and calls are refused past the most of those; what such a thread writes to outlives the worker; a call after an abandoned one is not ended before its first step; a stop ends the wait for a busy worker |
| `ProcessReadsTest` | A read given up fails as such, and its process rests while others are read; the end of the rest; the bound of resting processes; a stop |
| `ShutdownTest` | Step order, the same steps for every trigger, later calls, stop during work, and a stop that comes before a dedicated thread first runs. In a child process: Ctrl+C and Ctrl+Break, join expiry with exit code 70 within 6 s, also with the loader lock held, and the sessions stopped within 5 s of a console close, a logoff, a system shutdown and `WM_ENDSESSION` |
| `AbandonableTest` | A blocked abandonable thread is left running without a WARN, and writes nothing once the `LogSink` is gone |
| `ReleaseWorkTest` | Release work runs after the join and before the log closes; one that does not end is left within the bound of its trigger, holds no other, and writes nothing once the `LogSink` is gone; work ends in the time a thread that outlives the join leaves it; one that throws is logged |
| `StackCaptureLockTest` | The walker does not wait on a heap lock another thread holds, the module list and capture not on a held loader lock, nor `Submit` on the loader lock. Allocations are counted in Debug only |
| `DispatchWatchdogTest` | One stall gives one report, with the stack and the delay; a dispatcher drained in time gives none |
| `GenerationTest`, `ManualDispatcherTest`, `ConsoleDispatcherTest` | Stale results, and results after the dispatcher closes, are dropped |
| `LifecycleTest` | 1,000 create, work and shutdown cycles leave no `qi-` thread or handle |
| `HangWatchdogTest` | In a child process, a hung test ends with exit code 71 and every thread's stack |

Under emulation (`test_support::RunsEmulated`), `ShutdownTest`, `DispatchWatchdogTest`,
`HangWatchdogTest` and `StackCaptureLockTest` assert the unavailable result and no frames. The
heap-lock case drops its timing and allocation checks there; the loader-lock case keeps its timing
check.

The child-process cases run this test executable again with a `DISABLED_` test selected
(`test_support::RunThisExecutable`), since join expiry and the watchdog end their process.
Window close, File > Exit and `WM_ENDSESSION` are tested as `Shutdown` calls; `MainWindowTest` in
`src/ui` covers the window procedure that makes them.

`testing/` builds `qi::test_main`, the `main()` of every test executable (`QI_TEST_MAIN` in
`qi_add_test`): GoogleTest with `HangWatchdog`, which ends a test that runs past 120 s
(`--qi_hang_seconds=<n>`) after printing every thread's stack. It is under `src/workers` because it
starts its own thread, outside the `Workers` the tests count.
