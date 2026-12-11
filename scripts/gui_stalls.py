"""Checks the GUI lane's stalls against its WPR trace and lists the GDI objects behind a drift.

The GUI tests run under QI_GUI_STALLS write a clock mark, each stall and each GDI count that moved
to the stall file (src/ui/test/stall_file.h). For each test process with a stall or a drift, this
script dumps the process's lifetime from the trace (xperf dumper, -stacktimeshifting), then:

- From each stall it subtracts the UI thread's off-CPU time in GPU waits outside the stall's
  left-out spans (each first show's span less the UI tasks inside it), whose time the test already
  took off. A GPU wait is a switch-in whose blocking
  stack holds VIDMM_GLOBAL::WaitForFences under DxgkCddCreateAllocation (a GPU allocation), or
  VidSchFlushDevice or DxgkpCddSyncGPUAccess under DxgkCddSyncGPUAccess (a GDI copy through the
  display driver waiting for queued GPU work or for a lock of the graphics kernel). A remainder
  over 100 ms fails and prints the stall, the remainder and the longest other wait's stack.
- For each drift it follows the Win32k GdiHandleOperation events from the process's start to the
  failing reading and lists each object whose ownership by the process changed between the guard
  and the reading (created, destroyed, moved in or out by UpdateHandleOwner), with its handle,
  type, owner and stack, and the net change beside the test's delta. The model, assumed and not
  documented: GR_GDIOBJECTS counts the objects whose OwnerProcessId is the process, so an
  owner-0 (public) object does not count, and UpdateHandleOwner's OwnerProcessId is the new
  owner. An object first seen in an UpdateHandleOwner was not the process's: the dump starts at
  the process's start.

In the dumper output a Stack row belongs to the event row above it. A CSwitch row's stack is
the incoming thread's blocking stack; TmSinceLast is its off-CPU time, so the wait ran from the
row's time less TmSinceLast to the row's time. The mark's Sleep is the UI thread's switch-in
under KeDelayExecutionThread whose off-CPU time is closest to the mark's length; its start minus
the mark's start is the steady clock's offset into trace time. A process ID the trace reuses has
one lifetime per process; the one whose dump holds the mark is used.

A dump is deleted once its stalls pass and it has no drift; xperf's stderr goes to <dump>.err.

Usage: gui_stalls.py --stalls FILE --etl TRACE --xperf XPERF --work DIR [--dropped N]
--dropped is the count wpr -stop reported; with events dropped, a GDI listing can miss an object.
Exit code: 0 every stall within 100 ms, 1 a stall over it or not placed in the trace, 2 an error.
A drift leaves it unchanged: its test has already failed.
"""

from __future__ import annotations

import argparse
import dataclasses
import itertools
import re
import subprocess
import sys
import time
from collections.abc import Callable, Iterable
from pathlib import Path

LIMIT_US = 100_000
TEST_IMAGE = "qi_ui_gui_test.exe"
# GPU waits: the waiting frame and the display-driver call it sits under.
GPU_WAITS = (
    ("VIDMM_GLOBAL::WaitForFences", "DxgkCddCreateAllocation"),
    ("VidSchFlushDevice", "DxgkCddSyncGPUAccess"),
    ("DxgkpCddSyncGPUAccess", "DxgkCddSyncGPUAccess"),
)
SLEEP = "KeDelayExecutionThread"
GDI_EVENT = "Microsoft-Windows-Win32k/GdiHandleOperation/"
# Leading frames of every CSwitch stack: the stack walk and the switch itself.
_WALK = re.compile(
    r"^ntoskrnl\.exe!(Etw\w*|KeExpandKernelStackAndCalloutInternal|SwapContext|KiSwapContext"
    r"|KiSwapThread|KiCommitThreadWait)$"
)
_STACK_FRAMES = 25
_GDI_FRAMES = 60
_HANDLE_BITS = 0xFFFF_FFFF

# Runs xperf with the arguments, its output to the file.
Runner = Callable[[list[str], Path], None]


@dataclasses.dataclass
class Stall:
    test: str
    pid: int
    tid: int
    task: str
    start: int
    end: int
    shown: int
    shows: list[tuple[int, int]]


@dataclasses.dataclass
class Mark:
    tid: int
    start: int
    end: int


@dataclasses.dataclass
class Drift:
    test: str
    pid: int
    tid: int
    guard: int
    reading: int
    delta: int


@dataclasses.dataclass
class StallFile:
    marks: dict[tuple[int, int], Mark]
    stalls: list[Stall]
    drifts: list[Drift]


@dataclasses.dataclass
class SwitchIn:
    time: int
    off_cpu: int
    stack: list[str] = dataclasses.field(default_factory=list)

    @property
    def wait(self) -> tuple[int, int]:
        return (self.time - self.off_cpu, self.time)


@dataclasses.dataclass
class GdiEvent:
    kind: str
    time: int
    handle: int
    new_handle: int | None
    type: str
    owner: int
    stack: list[str] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class Change:
    label: str  # created, destroyed, moved in or moved out
    event: GdiEvent


@dataclasses.dataclass
class Result:
    stall: Stall
    gpu: int
    remainder: int
    top: SwitchIn | None
    top_off_cpu: int

    @property
    def passed(self) -> bool:
        return self.remainder <= LIMIT_US


def read_stall_file(lines: Iterable[str]) -> StallFile:
    """The marks by process and UI thread id, the stalls and the drifts, from the file's lines."""
    data = StallFile({}, [], [])
    for line in lines:
        fields = line.rstrip("\r\n").split("\t")
        if fields[0] == "mark" and len(fields) == 6:
            data.marks[(int(fields[2]), int(fields[3]))] = Mark(int(fields[3]), int(fields[4]),
                                                                 int(fields[5]))
        elif fields[0] == "stall" and len(fields) == 9:
            shows = []
            if fields[8] != "-":
                for span in fields[8].split(","):
                    first, last = span.split("-")
                    shows.append((int(first), int(last)))
            data.stalls.append(
                Stall(fields[1], int(fields[2]), int(fields[3]), fields[4], int(fields[5]),
                      int(fields[6]), int(fields[7]), shows))
        elif fields[0] == "gdi" and len(fields) == 7:
            data.drifts.append(Drift(fields[1], *(int(field) for field in fields[2:])))
        elif fields[0]:
            raise ValueError(f"stall file line not understood: {line!r}")
    return data


def process_ranges(lines: Iterable[str], pid: int) -> list[tuple[int, int]]:
    """Each lifetime of a GUI test process `pid` in trace microseconds, from xperf -a process."""
    pattern = re.compile(rf"^{re.escape(TEST_IMAGE)} \(\s*{pid}\)$")
    found = []
    for line in lines:
        fields = [field.strip() for field in line.split(",")]
        if len(fields) > 4 and fields[2] == "Process" and pattern.match(fields[4]):
            if fields[0].isdigit() and fields[1].isdigit():
                found.append((int(fields[0]), int(fields[1])))
    return found


def switch_ins(lines: Iterable[str], tid: int) -> list[SwitchIn]:
    """Every CSwitch row that switches `tid` in, with the Stack rows under it."""
    found: list[SwitchIn] = []
    current: SwitchIn | None = None
    for line in lines:
        fields = line.split(",")
        if len(fields) < 2 or fields[1].strip() == "TimeStamp":
            current = None
            continue
        kind = fields[0].strip()
        if kind == "Stack":
            if current is not None and len(fields) >= 6:
                current.stack.append(",".join(fields[5:]).strip())
            continue
        current = None
        if kind == "CSwitch" and len(fields) > 7 and fields[3].strip() == str(tid):
            current = SwitchIn(int(fields[1]), int(fields[6]))
            found.append(current)
    return found


def _handle(text: str) -> int:
    # GDI handles carry 32 bits; the dumper prints some sign-extended.
    return int(text, 16) & _HANDLE_BITS


def gdi_events(lines: Iterable[str], pid: int) -> list[GdiEvent]:
    """Every Win32k GDI handle event logged in process `pid`, owned by it, or of a handle an earlier
    kept event named, with its stack.

    The event-specific fields are read from the row's end: HandleValue, HandleType, SessionId,
    OwnerProcessId; TransformHandle has PreviousHandleValue and NewHandleValue in place of
    HandleValue.
    """
    found: list[GdiEvent] = []
    current: GdiEvent | None = None
    known: set[int] = set()
    process = re.compile(rf"\(\s*{pid}\)$")
    for line in lines:
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 2 or fields[1] == "TimeStamp":
            current = None
            continue
        if fields[0] == "Stack":
            if current is not None and len(fields) >= 6:
                current.stack.append(",".join(fields[5:]).strip())
            continue
        current = None
        if not fields[0].startswith(GDI_EVENT) or len(fields) < 13:
            continue
        kind = fields[0][len(GDI_EVENT):]
        owner = int(fields[-1])
        if kind == "TransformHandle":
            event = GdiEvent(kind, int(fields[1]), _handle(fields[-5]), _handle(fields[-4]),
                             fields[-3], owner)
        else:
            event = GdiEvent(kind, int(fields[1]), _handle(fields[-4]), None, fields[-3], owner)
        if not process.search(fields[2]) and owner != pid and event.handle not in known:
            continue
        known.add(event.handle)
        if event.new_handle is not None:
            known.add(event.new_handle)
        found.append(event)
        current = event
    return found


def ownership(events: list[GdiEvent], pid: int,
              span: tuple[int, int]) -> tuple[list[Change], int]:
    """The objects whose ownership by `pid` changed inside `span`, and the net change in the count.

    An object counts while it exists with OwnerProcessId `pid`. Events from the dump's start set
    each object's state at the span's start; a TransformHandle moves a known object to its new
    handle. A DestroyHandle of an object first seen counts when its owner is `pid`.
    """
    objects = itertools.count()
    keys: dict[int, int] = {}  # handle -> object
    owned: dict[int, bool] = {}  # object -> counted now
    before: dict[int, bool] = {}  # object -> counted at the span's start, once changed inside it
    last: dict[int, Change] = {}
    for event in sorted(events, key=lambda e: e.time):
        if event.time > span[1]:
            break
        if event.kind == "TransformHandle":
            if event.new_handle is not None and event.handle in keys:
                keys[event.new_handle] = keys.pop(event.handle)
            continue
        if event.kind == "CreateHandle":
            key = keys[event.handle] = next(objects)
            was, now, label = False, event.owner == pid, "created"
        elif event.kind == "DestroyHandle":
            known = keys.pop(event.handle, None)
            key = next(objects) if known is None else known
            was = event.owner == pid if known is None else owned[key]
            now, label = False, "destroyed"
        elif event.kind == "UpdateHandleOwner":
            key = keys.setdefault(event.handle, next(objects))
            was, now = owned.get(key, False), event.owner == pid
            label = "moved in" if now else "moved out"
        else:
            continue
        owned[key] = now
        if event.time >= span[0] and was != now:
            before.setdefault(key, was)
            last[key] = Change(label, event)
    changed = [key for key in before if owned[key] != before[key]]
    return ([last[key] for key in changed],
            sum(int(owned[key]) - int(before[key]) for key in changed))


def is_gpu_wait(switch: SwitchIn) -> bool:
    """True when the blocking stack holds a GPU wait with its display-driver call below it."""
    for wait, caller in GPU_WAITS:
        waits = [i for i, frame in enumerate(switch.stack) if frame.endswith(wait)]
        callers = [i for i, frame in enumerate(switch.stack) if frame.endswith(caller)]
        if waits and callers and min(waits) < max(callers):
            return True
    return False


def clock_offset(switches: list[SwitchIn], mark: Mark) -> int | None:
    """Trace time minus steady-clock time, from the mark's Sleep; None when it is not found."""
    length = mark.end - mark.start
    sleeps = [s for s in switches
              if s.off_cpu * 2 >= length and any(f.endswith(SLEEP) for f in s.stack)]
    if not sleeps:
        return None
    best = min(sleeps, key=lambda s: abs(s.off_cpu - length))
    return best.wait[0] - mark.start


def _overlap(a: tuple[int, int], b: tuple[int, int]) -> int:
    return max(0, min(a[1], b[1]) - max(a[0], b[0]))


def attribute(stall: Stall, switches: list[SwitchIn], offset: int) -> Result:
    """`stall` less its GPU waits outside its left-out spans, with `offset` into trace time."""
    span = (stall.start + offset, stall.end + offset)
    shows = [(first + offset, last + offset) for first, last in stall.shows]
    gpu = 0
    top: SwitchIn | None = None
    top_off_cpu = 0
    for switch in switches:
        clipped = (max(switch.wait[0], span[0]), min(switch.wait[1], span[1]))
        if clipped[1] <= clipped[0]:
            continue
        outside = (clipped[1] - clipped[0]) - sum(_overlap(clipped, show) for show in shows)
        if is_gpu_wait(switch):
            gpu += outside
        elif outside > top_off_cpu:
            top, top_off_cpu = switch, outside
    remainder = (stall.end - stall.start) - stall.shown - gpu
    return Result(stall, gpu, remainder, top, top_off_cpu)


def blocking_frames(switch: SwitchIn) -> str:
    """The blocking stack without the stack walk's frames, innermost first."""
    frames = list(switch.stack)
    while frames and _WALK.match(frames[0]):
        frames.pop(0)
    return " < ".join(frames[:_STACK_FRAMES])


def _ms(us: int) -> str:
    return f"{us / 1000:.1f}"


def describe(result: Result) -> list[str]:
    """The stall's line, and for a failure the longest other wait's stack."""
    stall = result.stall
    ms = _ms
    lines = [
        f"{'PASS' if result.passed else 'FAIL'} {stall.test} pid {stall.pid} tid {stall.tid} "
        f"{stall.task}: {ms(stall.end - stall.start)} ms, left out {ms(stall.shown)} ms, "
        f"GPU wait {ms(result.gpu)} ms, remainder {ms(result.remainder)} ms"]
    if not result.passed:
        if result.top is None:
            lines.append("  no wait in the remainder: on CPU")
        else:
            lines.append(f"  top blocking stack, {ms(result.top_off_cpu)} ms off CPU: "
                         f"{blocking_frames(result.top)}")
    return lines


def describe_drift(drift: Drift, events: list[GdiEvent], offset: int,
                   dropped: int | None = None) -> list[str]:
    """The drift's line, then each object whose ownership changed, in time order."""
    span = (drift.guard + offset, drift.reading + offset)
    changes, net = ownership(events, drift.pid, span)
    counts = ", ".join(f"{sum(1 for c in changes if c.label == label)} {label}"
                       for label in ("created", "destroyed", "moved in", "moved out"))
    inside = sum(1 for event in events if span[0] <= event.time <= span[1])
    lines = [f"GDI {drift.test} pid {drift.pid} tid {drift.tid}: delta {drift.delta}, net {net}: "
             f"{counts}; {inside} events in {_ms(span[1] - span[0])} ms "
             f"(trace {span[0]}-{span[1]} us)"
             + (f"; the trace dropped {dropped} events: an object can be missing"
                if dropped else "")]
    for change in sorted(changes, key=lambda c: c.event.time):
        event = change.event
        frames = [frame for frame in event.stack if not frame.startswith("ntoskrnl.exe!Etw")]
        lines.append(f"  {change.label} 0x{event.handle:08x} type {event.type} owner {event.owner} "
                     f"at {event.time} us: {' < '.join(frames[:_GDI_FRAMES]) or 'no stack'}")
    return lines


def _dropped(dropped: int | None) -> str:
    return "WPR dropped events not reported" if dropped is None else f"WPR dropped {dropped} events"


def _lines(path: Path) -> Iterable[str]:
    with path.open(encoding="latin-1") as handle:
        yield from handle


def _xperf(xperf: str, arguments: list[str], out: Path) -> None:
    errors = out.with_name(out.name + ".err")
    with out.open("wb") as stdout, errors.open("wb") as stderr:
        done = subprocess.run([xperf, *arguments], stdout=stdout, stderr=stderr, check=False)
    if done.returncode != 0:
        raise RuntimeError(f"xperf {' '.join(arguments)} exited {done.returncode}: see {errors}")
    if errors.stat().st_size == 0:
        errors.unlink()


def _remove(dump: Path) -> None:
    dump.unlink(missing_ok=True)
    dump.with_name(dump.name + ".err").unlink(missing_ok=True)


def _place(run: Runner, etl: Path, work: Path, processes: Path, pid: int,
           mark: Mark | None) -> tuple[Path, list[SwitchIn], int] | str:
    """The dump holding the mark, the UI thread's switch-ins and the clock offset, or why not."""
    if mark is None:
        return "no clock mark"
    lifetimes = process_ranges(_lines(processes), pid)
    if not lifetimes:
        return "process not in the trace"
    dumps = []
    for first, last in lifetimes:
        dump = work / (f"dump_{pid}.csv" if not dumps else f"dump_{pid}_{len(dumps)}.csv")
        dumps.append(dump)
        started = time.monotonic()
        run(["-i", str(etl), "-tle", "-tti", "-quiet", "-symbols", "-a", "dumper", "-range",
             str(first), str(last), "-stacktimeshifting", "-add_inline"], dump)
        print(f"dump {dump.name}: {dump.stat().st_size / 2**20:.0f} MB in "
              f"{time.monotonic() - started:.0f} s")
        switches = switch_ins(_lines(dump), mark.tid)
        offset = clock_offset(switches, mark)
        if offset is not None:
            for other in dumps[:-1]:
                _remove(other)
            return dump, switches, offset
    return f"clock mark not in {', '.join(str(dump) for dump in dumps)}"


def check(stall_file: Path, etl: Path, xperf: str, work: Path, run: Runner | None = None,
          dropped: int | None = None) -> int:
    def run_xperf(arguments: list[str], out: Path) -> None:
        _xperf(xperf, arguments, out)

    run = run or run_xperf
    data = read_stall_file(_lines(stall_file))
    keys = sorted({(s.pid, s.tid) for s in data.stalls} | {(d.pid, d.tid) for d in data.drifts})
    if not keys:
        print(f"no stall or GDI drift in {stall_file}; {_dropped(dropped)}")
        return 0
    processes = work / "processes.txt"
    run(["-i", str(etl), "-tle", "-tti", "-quiet", "-a", "process"], processes)
    failed = 0
    for pid, tid in keys:
        stalls = [s for s in data.stalls if (s.pid, s.tid) == (pid, tid)]
        drifts = [d for d in data.drifts if (d.pid, d.tid) == (pid, tid)]
        placed = _place(run, etl, work, processes, pid, data.marks.get((pid, tid)))
        if isinstance(placed, str):
            for stall in stalls:
                print(f"FAIL {stall.test} pid {pid} {stall.task}: {placed}")
            for drift in drifts:
                print(f"GDI {drift.test} pid {pid}: delta {drift.delta}, not listed: {placed}")
            failed += len(stalls)
            continue
        dump, switches, offset = placed
        passed = True
        for stall in stalls:
            result = attribute(stall, switches, offset)
            for line in describe(result):
                print(line)
            passed = passed and result.passed
            failed += 0 if result.passed else 1
        if drifts:
            events = gdi_events(_lines(dump), pid)
            for drift in drifts:
                for line in describe_drift(drift, events, offset, dropped):
                    print(line)
        if passed and not drifts:
            _remove(dump)
    print(f"{len(data.stalls) - failed} of {len(data.stalls)} stalls within {LIMIT_US // 1000} ms "
          f"after the left-out time and GPU waits; GDI drifts: {len(data.drifts)}; "
          f"{_dropped(dropped)}")
    return 1 if failed else 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--stalls", type=Path, required=True)
    parser.add_argument("--etl", type=Path, required=True)
    parser.add_argument("--xperf", required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--dropped", type=int)
    arguments = parser.parse_args(argv)
    try:
        return check(arguments.stalls, arguments.etl, arguments.xperf, arguments.work,
                     dropped=arguments.dropped)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"error: {error}")
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
