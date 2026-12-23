# ETW calls: sessions, stacks and state requests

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

The callback reads an event's stack from its extended data: the
`EVENT_HEADER_EXT_TYPE_STACK_TRACE64` or `_STACK_TRACE32` item, a 64-bit match id followed by the
return addresses, 8 or 4 bytes each, innermost first. `EtwEvent::stack` views the addresses and
`stack_frame_bytes` gives their size; an event without the item has an empty stack.
