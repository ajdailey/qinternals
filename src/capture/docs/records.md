# Records

The fields of a `RawRecord` per operation, from the decoders of [`capture`](../README.md).

Each decoder reads its fields by name through the event's layout (`etw::PayloadReader`, every read
bounds-checked), built in for the kernel events ([etw](../../etw/README.md#classic-kernel-events))
and TDH's for the others, except the FileIo map events, which have no schema and decode by
`etw::ReadMapFile`, FileIo name events without a schema, which decode by `etw::ReadFileName`, and
Image events, which decode by `etw::ReadImage`.
A missing layout, a missing required field or a cut payload fails the event (decode failed); an
event no later stage needs decodes to nothing. The record's time is the event's QPC time stamp;
its PID and thread are the header's unless the table says otherwise.

| Operation | Fields |
|---|---|
| `kFileCreate` | `irp`, `object` (file object), `key` (file key), `tid` (issuing thread), `info` (create options), `info2` (attributes), `value2` (share access); name: the path |
| `kFileRead`, `kFileWrite` | `irp`, `object`, `key`, `value` (byte offset), `size` |
| Other Kernel-File IRP operations | `irp`, `object`, `key`, `info` (information class); name: the directory pattern; detail: the delete, rename or link target |
| `kFileOperationEnd` | `irp`, `status`, `value` (extra information) |
| `kFileName`, `kFileNameDelete` | `key`, `object`; name |
| Kernel-Registry key and value operations | `status` (when the event has one), `object` (key object), `key` (base object), `info` (disposition, type or information class), `info2` (index), `size` (data size); name: relative or key name; detail: base or value name |
| `kRegKeyName`, `kKcbName`, `kKcbNameDelete` | `object` (key object or KCB); name |
| `kKcbOperation` | `object` (KCB), `info` (the classic opcode of a key operation) |
| `kProcessStart` | `pid` (the new process), `info2` (parent PID), `value` (create time); name: the image |
| `kProcessStop` | `pid`, `info2` (exit code) |
| `kThreadStart`, `kThreadStop` | `pid`, `value` (thread ID) |
| `kImageLoad`, `kImageUnload` | `pid`, `key` (image base), `value` (size); name |
| Kernel-Network | `pid` (the payload's), `size`, `info` (source port high 16 bits, destination port low, host order); name: `saddr`, detail: `daddr` (4 or 16 bytes, `kIpv6`) |
| `kMapFile`, `kUnmapFile`, `kMapFileRundown` | `pid` (the payload's, the header's when 0), `object` (view base), `key` (file key), `value` (view size), `value2` (byte offset), `irp` (misc), `info` (opcode) |
| `kKernelFileName`, `kKernelFileNameDelete` | `object` (file object, or file key in a rundown); name |
| `kUserStack` | `pid`, `tid`; stack: the user part of the stack of the record with its match id |
| `kKernelFileCreate` | `irp`, `object`, `tid`, `info`, `info2`, `value2`; name: the open path |
| `kKernelFileOperation` | `irp`, `object`, `key`, `tid`, `info` (opcode) |
| `kFilterOperation` | `irp`, `object`, `key`, `tid`, `info` (IRP major function), `value` (the callback's address); the volume and device control functions only |
| `kKernelProcessStart`, `kKernelProcessRundown`, `kKernelProcessEnd` | `pid`, `info2` (parent PID), `key` (process key), `value` (exit status); name: the ANSI image name (`kAnsiName`); detail: the command line, cut by the kernel at 512 characters (measured on 20348) or 1024 (26100 and 26300; 19045 not measured) |
| `kKernelImageRundown`, `kKernelImageLoad`, `kKernelImageUnload` | An image loaded when the session started, a later load, an unload: `pid`, `key` (image base), `value` (size); name: the NT path. Other Image events decode to nothing |

A record's stack is the event's (`Part::kStack`), return addresses of 8 bytes each, innermost first.
Two rules keep the stacks that no row uses out of the manifest channel, where they would cut the
time its parts hold by a third:

- The session asks for the stacks of the events that make a row only (`MakesRow`, `FileStackEvents`,
  `RegistryStackEvents`). When Windows refuses that filter, the capture runs without it, with one
  WARN.
- `CaptureSink` drops the stack of a completion, name or path.

Windows can capture a stack in two parts, each in an event of its own ([native
etw.md](../../native/docs/etw.md#stacks)). Both records then have `record_flag::kStackMatch` and the
8-byte match id in front of the addresses. The user part is a `kUserStack` record, which the merge
joins to the other ([merge.md](merge.md#stacks-in-two-parts)).
