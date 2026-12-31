# ETW calls: sessions, stacks and state requests

The calls of `etw_calls.h` and `etw_filter_events.h`. Part of [`native`](../README.md).

## ETW calls

`etw_calls.h` wraps the documented controller, consumer and TDH calls that
[`etw`](../../etw/README.md) builds on: static imports (`advapi32`, `tdh`), no probe.

- `StartSession` starts a real-time session, in system-logger mode when asked, with query
  performance counter time stamps; `StartRealTimeSession` is the same with the system's buffer
  settings. Without administrator rights or Performance Log Users membership it fails with
  `ERROR_ACCESS_DENIED`.
- `EtwSession::Stop` stops the session by its handle and returns the losses the stop call reports,
  the session's final counts. It releases the handle on success and when the session is not running
  (`ERROR_WMI_INSTANCE_NOT_FOUND`), and keeps it on any other failure. `StopByName` makes the same
  call by the session's name and releases the handle alike. The destructor stops a session still
  held, by its name when the handle fails.
- `OpenRealTimeTrace` hands each event to an `EtwEventSink` as an `EtwEvent`. Its time stays a query
  performance counter value (`PROCESS_TRACE_MODE_RAW_TIMESTAMP`; without it `ProcessTrace` converts
  each time to system time). Its stack can be one part of two ([Stacks](#stacks)).
  Its payload, its stack and its system record are valid during the callback only, and
  `QueryEventLayout` (`TdhGetEventInformation`) reads the record, so call it there.
- `ProcessRealTimeTrace` blocks until its `EtwTrace` closes or the session stops.
- `ListSessionNames` doubles its `QueryAllTracesW` array on `ERROR_MORE_DATA`, up to 1,024 sessions.

## Session settings

`StartSession` (`etw_calls.h`) fills `EVENT_TRACE_PROPERTIES` from `EtwSessionSettings`:

| Setting | Property | 0 means |
|---|---|---|
| `mode` | `LogFileMode`: `EVENT_TRACE_REAL_TIME_MODE`, plus `EVENT_TRACE_SYSTEM_LOGGER_MODE` for `kSystemLogger` | - |
| `buffer_kib`, `minimum_buffers`, `maximum_buffers` | `BufferSize`, `MinimumBuffers`, `MaximumBuffers` | The system's choice |
| `flush_seconds` | `FlushTimer`, in seconds | Buffers are flushed when full |
| `classic_flags` | `EnableFlags`, read in system-logger mode only | No classic events |

A system-logger session receives the SystemTraceProvider's classic kernel events and takes one of
its eight slots (Windows 8 and later). The capture's kernel session and the map-file rundown each
take one; `NT Kernel Logger` is never started or stopped.

The flush timer has no documented unit below one second: a millisecond timer needs a logging-mode
flag the SDK headers do not define, so `StartSession` does not offer one. `FlushSession` flushes the
buffers on demand (`EVENT_TRACE_CONTROL_FLUSH`).

`EnableFilterEvents` (`etw_filter_events.h`) adds the minifilter callback events to a running
system-logger session. `EnableFlags` has no flag for them; the group masks of
`TraceSetInformation(TraceSystemTraceEnableFlagsInfo)` do, eight `ULONG`s whose layout and group bits
the SDK does not define. The call reads the masks, sets the bit of the pre-operation callbacks, writes
them and reads them back: it fails with the system's error, or when the bit did not stay. A failure
after the write restores the masks read first, so no filter event follows a failed call.

`EnableProvider` passes `ENABLE_TRACE_PARAMETERS` (version 2) to `EnableTraceEx2`, with
`EVENT_ENABLE_PROPERTY_STACK_TRACE` when the provider asks for stacks. A provider with
`rundown_keywords` then gets `EVENT_CONTROL_CODE_CAPTURE_STATE` with those keywords: Kernel-File
logs its file name rundown.

## Stacks

An event's stack is one item of its extended data: `EVENT_HEADER_EXT_TYPE_STACK_TRACE64`, or
`_STACK_TRACE32`, with a 64-bit match id and then the return addresses, 8 or 4 bytes each, innermost
first. `EtwEvent::stack` views them as 64-bit values, copied to a buffer of the callback without an
allocation and cut at `kMaxEtwStackFrames` (256). `EtwEvent::stack_match` is the match id.

The match id is 0 when the item has the whole stack. Where Windows cannot capture the user part with
the event, the item has the kernel part and an id that is not 0. The user part then follows as the
stack of an event of its own, with the same id: `Microsoft-Windows-Kernel-EventTracing`
`{B675EC37-BDB6-4648-BC92-F3FDC74D3CA2}`, event 18, without a payload, from the same process and
thread. The session gets it without enabling that provider. The match id is documented; the event is
as measured on 26300, where:

- only Kernel-File events came in two parts, most of them completions;
- the user part was usually the next event and at most 2.37 s later;
- no id had more than one kernel and one user part, so an id was unique in its session.

A provider with `stack_events` gets an `EVENT_FILTER_TYPE_STACKWALK` filter
(`EVENT_FILTER_EVENT_ID`, `FilterIn`, at most 64 ids), so Windows captures the stacks of those
events only. `EnableProvider` fails when Windows refuses the filter. `etw::EnableWithStackFilter`
then enables the provider without it.
