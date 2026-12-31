# ETW calls: sessions, stacks and state requests

The calls of `etw_calls.h` and `etw_filter_events.h`. Part of [`native`](../README.md).

## ETW calls

`etw_calls.h` wraps the documented controller, consumer and TDH calls that
[`etw`](../../etw/README.md) builds on: static imports (`advapi32`, `tdh`), no probe.

- `StartSession` starts a real-time session, in system-logger mode when asked. Without administrator
  rights or Performance Log Users membership it fails with `ERROR_ACCESS_DENIED`.
- `EtwSession::Stop` stops the session by its handle and returns its final losses. It releases the
  handle on success and when the session is not running, and keeps it on any other failure;
  `StopByName` then makes the same call by name. The destructor stops a session still held.
- `OpenRealTimeTrace` hands each event to an `EtwEventSink` as an `EtwEvent`, whose time stays a
  query performance counter value and whose stack can be one part of two ([Stacks](#stacks)). Its
  payload, its stack and its system record are valid during the callback only, and
  `QueryEventLayout` reads the record, so call it there.
- `ProcessRealTimeTrace` blocks until its `EtwTrace` closes or the session stops.

## Session settings

A buffer value or flush timer of 0 in `EtwSessionSettings` is the system's choice; the flush timer
has no documented unit below one second. `classic_flags` are read in system-logger mode only. A
system-logger session takes one of the eight slots Windows has; the capture's kernel session and the
map-file rundown each take one. `NT Kernel Logger` is never started or stopped.

`EnableFilterEvents` (`etw_filter_events.h`) adds the minifilter callback events to a running
system-logger session through the group masks of `TraceSetInformation`, whose layout the SDK does
not define. It reads the masks back and fails when the bit did not stay; a failure after the write
restores the masks read first, so no filter event follows a failed call.

`EnableProvider` requests the state events of a provider with `rundown_keywords` after the enable:
Kernel-File logs its file name rundown.

## Stacks

`EtwEvent::stack` has the return addresses, innermost first, cut at `kMaxEtwStackFrames` (256).
`EtwEvent::stack_match` is 0 when it is the whole stack. Where Windows cannot capture the user part
with the event, the event has the kernel part and an id that is not 0. The user part then follows,
seconds later at most, as the stack of an event of its own with the same id:
`Microsoft-Windows-Kernel-EventTracing`, event 18, from the same process and thread. The session
gets it without enabling that provider. The match id is documented; the event and the uniqueness of
an id in its session are as measured on 26300.

A provider with `stack_events` (at most 64 ids) gets the stacks of those events only.
`EnableProvider` fails when Windows refuses that filter; `etw::EnableWithStackFilter` then enables
the provider without it.
