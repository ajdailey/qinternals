"""The thread switches in a dump and the thread that ended each wait, for gui_stalls.py.

A CSwitch row's Stack rows are the incoming thread's blocking stack; its wait ran from the row's
time less TmSinceLast to the row's time. A ReadyThread row's Process Name and ThreadID are the
readier, Rdy Process Name and Rdy TID the readied thread, and its Stack rows the readier's stack as
it readied the thread (the releasing stack). The readier of a wait is the last ReadyThread row that
readies the waiting thread from the wait's start to its switch-in, both included.

follow() takes only a UI wait whose blocking stack holds a lock frame (LOCK_WAIT) or a surface wait
(SURFACE_WAITS); it subtracts parts of the wait only up to the readier's release, and the time from
the release to the switch-in counts against the limit. A readier's own wait counts only when it
ends at or before the release. In order:

- a wait with several ReadyThread rows is not subtracted;
- a DPC (InDPC set, or a DPC_DISPATCH frame on the releasing stack) is classified by the frames
  the dispatcher called, since the row names the interrupted thread: a frame in DPC_IMAGES gives
  "GPU completion (DPC)"; otherwise, or with no DPC_DISPATCH frame, not subtracted;
- on a lock hop, a readier of the stalled process ends the chain, not subtracted (a cycle);
- each wait of another process's readier is blocked on the stalled process, not subtracted, when
  it has no ReadyThread row or several, a non-DPC row of the stalled process readied it, or a
  non-DPC row of a thread the chain did not follow readied it and that thread's waits are blocked
  in turn or lie past MAX_READIERS readiers; the rest goes on;
- the readier's GPU waits (GPU_WAITS) give "chained <form>" for their overlap with the window;
- the rest goes to "system graphics" when the readier is another process's thread whose releasing
  stack is graphics work (graphics_work);
- otherwise, when the readier was in a lock wait (LOCK_WAIT), the rest inside its longest such wait
  is classified by that wait's readier, at most MAX_READIERS readiers in all;
- what remains is not subtracted.
"""

from __future__ import annotations

import dataclasses
import re
import sys
from collections.abc import Iterable

Span = tuple[int, int]

# GPU waits: the waiting frame, the display-driver call it sits under, and the form's name.
GPU_WAITS = (
    ("VIDMM_GLOBAL::WaitForFences", "DxgkCddCreateAllocation", "allocation fence wait"),
    ("VidSchFlushDevice", "DxgkCddSyncGPUAccess", "flush"),
    ("DxgkpCddSyncGPUAccess", "DxgkCddSyncGPUAccess", "GDI sync lock"),
)
SYSTEM_GRAPHICS = "system graphics"
GPU_COMPLETION = "GPU completion (DPC)"
# Every subtracted form, in the order a stall's line lists them.
FORMS = ([form for _, _, form in GPU_WAITS] + [f"chained {form}" for _, _, form in GPU_WAITS]
         + [SYSTEM_GRAPHICS, GPU_COMPLETION])
# Graphics work on a releasing stack: these images, and in win32k only the GDI and DirectX path.
GRAPHICS_IMAGES = re.compile(
    r"^(dxgkrnl\.sys|dxgmms\w*\.sys|cdd\.dll|dwm\.exe|dwmcore\.dll|udwm\.dll|dwmredir\.dll"
    r"|dwmghost\.dll|dwminit\.dll)$")
WIN32K_IMAGES = re.compile(r"^win32k\w*\.sys$")
GDI_PATH = re.compile(r"(^|::)(Gre|Eng|Dxgk|NtGdi|Sprite|Compositor|Redirect)")
# A win32k message queue, input or other USER call: the release is not graphics work.
USER_PATH = re.compile(r"(^|::)(NtUser|xxx|zzz|RawInputThread)")
# The graphics kernel, the display driver and display miniports, for a DPC's releasing stack.
DPC_IMAGES = frozenset((
    "dxgkrnl.sys", "dxgmms1.sys", "dxgmms2.sys", "cdd.dll", "basicdisplay.sys", "igdkmd64.sys",
    "igdkmdn64.sys", "igdkmdnd64.sys", "nvlddmkm.sys", "amdkmdag.sys", "atikmdag.sys"))
DPC_DISPATCH = re.compile(
    r"^ntoskrnl\.exe!(KiRetireDpcList|KiExecuteAllDpcs|KiInterruptDispatch\w*)$")
# InDPC values that mean not in a DPC.
_NOT_DPC = frozenset(("", "0", "false", "no"))
# ERESOURCE waits (the GDI semaphore, the USER lock) and push locks.
LOCK_WAIT = re.compile(r"!(ExpWaitForResource|EngAcquireSemaphore\w*|EnterCrit\w*"
                       r"|ExfAcquirePushLock\w*)$")
# Surface waits: the GDI surface's staging copy and the GPU_WAITS frames.
SURFACE_WAITS = ("CStagingPool::GetGdiSurface",
                 *sorted({frame for wait in GPU_WAITS for frame in wait[:2]}))
NOT_FOLLOWED = "not a lock or surface wait"
MAX_READIERS = 3
# Leading frames of every CSwitch and ReadyThread stack: the stack walk and the switch itself.
_WALK = re.compile(
    r"^ntoskrnl\.exe!(Etw\w*|KeExpandKernelStackAndCalloutInternal|KiExpandKernelStack\w*"
    r"|SwapContext|KiSwapContext|KiSwapThread|KiCommitThreadWait)$"
)
_RELEASE_FRAMES = 8
_PROCESS = re.compile(r"^(.*\S)\s*\(\s*(\d+)\)$")


@dataclasses.dataclass
class SwitchIn:
    time: int
    off_cpu: int
    stack: list[str] = dataclasses.field(default_factory=list)

    @property
    def wait(self) -> Span:
        return (self.time - self.off_cpu, self.time)


@dataclasses.dataclass
class Ready:
    time: int
    process: str
    pid: int
    tid: int
    stack: list[str] = dataclasses.field(default_factory=list)
    in_dpc: bool = False

    @property
    def dpc(self) -> bool:
        return self.in_dpc or any(DPC_DISPATCH.match(frame) for frame in self.stack)

    def __str__(self) -> str:
        return f"a DPC in {self.process}({self.pid}) tid {self.tid}" if self.dpc else \
            f"{self.process}({self.pid}) tid {self.tid}"


@dataclasses.dataclass
class Threads:
    switches: dict[int, list[SwitchIn]]  # by the thread switched in
    readies: dict[int, list[Ready]]  # by the thread readied


@dataclasses.dataclass
class Part:
    form: str
    span: Span  # the subtracted part of the wait
    readiers: list[Ready]  # the first readier first; the last one decides
    wait: Span | None  # the last readier's wait overlapping the part; None when on CPU


@dataclasses.dataclass
class Chain:
    readiers: list[Ready]  # every readier followed, the first first
    parts: list[Part]
    verdict: str  # why the rest of the wait before the release is not subtracted

    @property
    def form(self) -> str | None:
        return self.parts[0].form if self.parts else None


def read_threads(lines: Iterable[str], tids: set[int] | None = None) -> Threads:
    """Every CSwitch row's switch-in and every ReadyThread row with its Stack rows, of the
    threads `tids` (switched in or readied) or of every thread."""
    threads = Threads({}, {})
    current: list[str] | None = None
    for line in lines:
        fields = line.split(",")
        if len(fields) < 2 or fields[1].strip() == "TimeStamp":
            current = None
            continue
        kind = fields[0].strip()
        if kind == "Stack":
            if current is not None and len(fields) >= 6:
                current.append(sys.intern(",".join(fields[5:]).strip()))
            continue
        current = None
        if kind == "CSwitch" and len(fields) > 7:
            tid = int(fields[3])
            if tids is None or tid in tids:
                switch = SwitchIn(int(fields[1]), int(fields[6]))
                threads.switches.setdefault(tid, []).append(switch)
                current = switch.stack
        elif kind == "ReadyThread" and len(fields) > 5:
            readied = int(fields[5])
            process = _PROCESS.match(fields[2].strip())
            if (tids is None or readied in tids) and process:
                in_dpc = len(fields) > 9 and fields[9].strip().lower() not in _NOT_DPC
                ready = Ready(int(fields[1]), process[1], int(process[2]), int(fields[3]),
                              in_dpc=in_dpc)
                threads.readies.setdefault(readied, []).append(ready)
                current = ready.stack
    return threads


def gpu_wait_form(switch: SwitchIn) -> str | None:
    """The form of the GPU wait whose frame the blocking stack holds above its display-driver
    call; None when it holds none."""
    for wait, caller, form in GPU_WAITS:
        waits = [i for i, frame in enumerate(switch.stack) if frame.endswith(wait)]
        callers = [i for i, frame in enumerate(switch.stack) if frame.endswith(caller)]
        if waits and callers and min(waits) < max(callers):
            return form
    return None


def inner_frames(stack: list[str]) -> list[str]:
    """The stack without the stack walk's leading frames, innermost first."""
    frames = list(stack)
    while frames and _WALK.match(frames[0]):
        frames.pop(0)
    return frames


def release_frames(ready: Ready) -> list[str]:
    """The releasing stack without the stack walk's frames; for a DPC, only the frames above the
    first DPC_DISPATCH frame."""
    frames = inner_frames(ready.stack)
    dispatch = next((i for i, frame in enumerate(frames) if DPC_DISPATCH.match(frame)), None)
    return frames if dispatch is None else frames[:dispatch]


def graphics_work(stack: list[str]) -> bool:
    """Whether the innermost deciding frame of the releasing stack is graphics work: any frame in
    GRAPHICS_IMAGES, or a win32k frame on GDI_PATH. A win32k frame on USER_PATH decides against;
    other frames do not decide."""
    for frame in inner_frames(stack):
        image, _, function = frame.partition("!")
        image = image.lower()
        if GRAPHICS_IMAGES.match(image):
            return True
        if WIN32K_IMAGES.match(image):
            if USER_PATH.search(function):
                return False
            if GDI_PATH.search(function):
                return True
    return False


def overlap(a: Span, b: Span) -> int:
    return max(0, min(a[1], b[1]) - max(a[0], b[0]))


def clip(spans: list[Span], bound: Span) -> list[Span]:
    """The parts of `spans` inside `bound`."""
    inside = [(max(s[0], bound[0]), min(s[1], bound[1])) for s in spans]
    return [s for s in inside if s[1] > s[0]]


def minus(spans: list[Span], cuts: list[Span]) -> list[Span]:
    """The parts of `spans` outside every cut."""
    for cut in cuts:
        spans = [piece for s in spans
                 for piece in ((s[0], min(s[1], cut[0])), (max(s[0], cut[1]), s[1]))
                 if piece[1] > piece[0]]
    return spans


def readies(threads: Threads, tid: int, wait: Span) -> list[Ready]:
    """The ReadyThread rows readying `tid` inside `wait`, both ends included, in time order."""
    return sorted((r for r in threads.readies.get(tid, []) if wait[0] <= r.time <= wait[1]),
                  key=lambda r: r.time)


def readier(threads: Threads, tid: int, wait: Span) -> Ready | None:
    """The last ReadyThread row readying `tid` inside `wait`, both ends included."""
    rows = readies(threads, tid, wait)
    return rows[-1] if rows else None


def lock_wait(switch: SwitchIn) -> bool:
    return any(LOCK_WAIT.search(frame) for frame in switch.stack)


def followed(switch: SwitchIn) -> bool:
    """Whether the blocking stack holds a lock frame or a surface wait."""
    return lock_wait(switch) or any(frame.endswith(wait) for frame in switch.stack
                                    for wait in SURFACE_WAITS)


def _blocked(threads: Threads, pid: int, ready: Ready, window: list[Span], chained: set[int],
             depth: int) -> list[Span]:
    """The parts of `window` in the waits of `ready`'s thread, ending at or before its release,
    that are blocked on process `pid` or unresolved (_reaches); `depth` readiers are followed."""
    spans: list[Span] = []
    for s in threads.switches.get(ready.tid, []):
        inside = clip(window, s.wait)
        if s.time <= ready.time and inside and _reaches(threads, pid, ready.tid, s.wait, inside,
                                                        chained, depth):
            spans += inside
    return spans


def _reaches(threads: Threads, pid: int, tid: int, wait: Span, inside: list[Span],
             chained: set[int], depth: int) -> bool:
    """Whether `tid`'s `wait` is blocked on process `pid` or unresolved: no ReadyThread row or
    several, a non-DPC row of `pid`, or a non-DPC row of a thread outside `chained` whose waits in
    `inside` are, or that lies past MAX_READIERS readiers."""
    rows = readies(threads, tid, wait)
    if len(rows) != 1:
        return True
    row = rows[0]
    if row.dpc:
        return False
    if row.pid == pid:
        return True
    if row.tid in chained:
        return False
    return depth >= MAX_READIERS or bool(_blocked(threads, pid, row, inside, chained, depth + 1))


def follow(threads: Threads, pid: int, tid: int, switch: SwitchIn) -> Chain:
    """The subtracted parts of `tid`'s wait before `switch`, `pid` the stalled process."""
    chain = Chain([], [], NOT_FOLLOWED)
    if followed(switch):
        _hop(threads, pid, tid, switch.wait, [switch.wait], chain)
    return chain


def _hop(threads: Threads, pid: int, waiter: int, wait: Span, window: list[Span],
         chain: Chain) -> None:
    """Classifies `window`, inside `waiter`'s `wait`, by the wait's readier."""
    rows = readies(threads, waiter, wait)
    if not rows:
        chain.verdict = "no ReadyThread row"
        return
    ready = rows[-1]
    chain.readiers.append(ready)
    readiers = list(chain.readiers)
    if len(rows) > 1:
        chain.verdict = "several ReadyThread rows"
        return
    window = clip(window, (wait[0], ready.time))
    chain.verdict = "time after the release"
    if not window:
        return
    if ready.dpc:
        if not any(DPC_DISPATCH.match(frame) for frame in ready.stack):
            chain.verdict = "DPC, stack not separable"
        elif any(f.split("!", 1)[0].lower() in DPC_IMAGES for f in release_frames(ready)):
            chain.parts += [Part(GPU_COMPLETION, s, readiers, None) for s in window]
        else:
            chain.verdict = "DPC, not graphics code"
        return
    if len(readiers) > 1 and ready.pid == pid:
        chain.verdict = "cycle: a lock hop back to the test process"
        return
    blocked = (_blocked(threads, pid, ready, window, {r.tid for r in readiers}, len(readiers))
               if ready.pid != pid else [])
    if blocked:
        chain.verdict = "blocked on the test process"
        window = minus(window, blocked)
        if not window:
            return
    waits = [s for s in threads.switches.get(ready.tid, [])
             if s.time <= ready.time and clip(window, s.wait)]
    gpu = [(s, form) for s in waits if (form := gpu_wait_form(s)) is not None]
    for s, form in gpu:
        chain.parts += [Part(f"chained {form}", piece, readiers, s.wait)
                        for piece in clip(window, s.wait)]
    rest = minus(window, [s.wait for s, _ in gpu])
    if not rest:
        return
    if ready.pid != pid and graphics_work(ready.stack):
        for piece in rest:
            longest = max(waits, key=lambda s: overlap(s.wait, piece), default=None)
            on = longest.wait if longest is not None and overlap(longest.wait, piece) else None
            chain.parts.append(Part(SYSTEM_GRAPHICS, piece, readiers, on))
        return
    locks = [s for s in waits if lock_wait(s) and clip(rest, s.wait)]
    chain.verdict = "test process" if ready.pid == pid else "not graphics code"
    if locks and len(readiers) < MAX_READIERS:
        lock = max(locks, key=lambda s: sum(overlap(s.wait, piece) for piece in rest))
        _hop(threads, pid, ready.tid, lock.wait, clip(rest, lock.wait), chain)


def _readiers(readiers: list[Ready]) -> str:
    return "readied by " + ", in a lock wait readied by ".join(str(r) for r in readiers)


def _frames(ready: Ready) -> str:
    return " < ".join(release_frames(ready)[:_RELEASE_FRAMES]) or "no stack"


def describe_chain(chain: Chain) -> str:
    """Each readier, the first first, then the last readier's top releasing frames."""
    if not chain.readiers:
        return "not followed" if chain.verdict == NOT_FOLLOWED else "no ReadyThread row in the wait"
    text = _readiers(chain.readiers)
    if chain.verdict == "no ReadyThread row":
        return text + ", in a lock wait with no ReadyThread row"
    return f"{text}: {_frames(chain.readiers[-1])}"


def _ms(us: int) -> str:
    return f"{us / 1000:.1f}"


def chained_lines(parts: list[tuple[SwitchIn, Part, int]]) -> list[str]:
    """One line per subtracted part, by form then time subtracted: the time inside the stall, the
    wait's length, the readiers, the deciding readier's overlapping wait and releasing frames."""
    lines = []
    for switch, part, time in sorted(parts, key=lambda p: (FORMS.index(p[1].form), -p[2])):
        if part.wait is None:
            readier_wait = "no readier wait in it"
        else:
            readier_wait = (f"readier's wait {_ms(part.wait[1] - part.wait[0])} ms, "
                            f"{_ms(overlap(part.wait, switch.wait))} ms inside")
        lines.append(f"  {part.form} {_ms(time)} ms of a {_ms(switch.off_cpu)} ms wait, "
                     f"{_readiers(part.readiers)}; {readier_wait}: {_frames(part.readiers[-1])}")
    return lines
