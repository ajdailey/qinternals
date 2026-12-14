"""Checks the GUI lane's stalls against its WPR trace and lists the GDI objects behind a drift.

The GUI tests run under QI_GUI_STALLS write a clock mark, each stall and each GDI count that moved
to the stall file (src/ui/test/stall_file.h). For each test process with a stall or a drift, this
script dumps from the trace (xperf dumper, -stacktimeshifting) the start of the process, in 5 s
pieces up to 30 s, until one holds the first mark, then each stall and each drift's guard-to-reading
span with 1 s on both sides, overlapping spans in one dump, so dump size grows with the stalls and
drifts, not with the run. Then:

- From each stall it subtracts the UI thread's off-CPU time in GPU waits outside the stall's
  left-out spans (each first show's span less the UI tasks inside it), whose time the test already
  took off. A GPU wait is a switch-in whose blocking stack holds VIDMM_GLOBAL::WaitForFences
  under DxgkCddCreateAllocation (a GPU allocation), or VidSchFlushDevice or DxgkpCddSyncGPUAccess
  under DxgkCddSyncGPUAccess (a GDI copy through the display driver waiting for queued GPU work or
  for a lock of the graphics kernel). Parts of a lock or surface wait count by the thread that
  readied the UI thread (gui_stalls_chain.py). A remainder over 100 ms fails and prints the stall,
  the remainder, and the longest other wait's stack and readier. A stall with a GPU wait, passing
  or failing, also prints the time in each form and each part counted by its readier.
- For each drift it follows the Win32k GdiHandleOperation events from the dump's start to the
  failing reading and lists each object whose ownership by the process changed between the guard
  and the reading (created, destroyed, moved in or out by UpdateHandleOwner), with its handle,
  type, owner and stack, and the net change beside the test's delta. The model, assumed and not
  documented: GR_GDIOBJECTS counts the objects whose OwnerProcessId is the process, so an
  owner-0 (public) object does not count, and UpdateHandleOwner's OwnerProcessId is the new
  owner. An object first seen in an UpdateHandleOwner is taken as not the process's before it,
  and an object the process held before the dump is missed when only another process logs its
  change. Both are assumed.

In the dumper output a Stack row belongs to the event row above it. A CSwitch row's stack is
the incoming thread's blocking stack; TmSinceLast is its off-CPU time, so the wait ran from the
row's time less TmSinceLast to the row's time. The Sleep of the process's first mark is the UI
thread's switch-in under KeDelayExecutionThread whose off-CPU time is closest to the mark's
length; its start minus the mark's start is the steady clock's offset into trace time. A process
ID the trace reuses has one lifetime per process; the one whose start holds the mark is used.

The mark's dumps are deleted once it is placed, a stall's dump once its stalls pass within 100 ms
without the parts counted by their readier and it has no drift; xperf's stderr goes to <dump>.err.

Usage: gui_stalls.py --stalls FILE --etl TRACE --xperf XPERF --work DIR [--dropped N]
       [--max-seconds S]
--dropped is the count wpr -stop reported; with events dropped, a GDI listing can miss an object.
With events dropped or --dropped absent, no part of a wait counts by its readier.
--max-seconds bounds the trace time dumped in all (about 0.3 GB a second); a stall or drift whose
dump would pass it prints "not placed: outside the dumped windows", and such a stall fails.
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

from gui_stalls_chain import (FORMS, Chain, Part, Span, SwitchIn, chained_lines, describe_chain,
                              follow, gpu_wait_form, inner_frames, read_threads)

LIMIT_US = 100_000
TEST_IMAGE = "qi_ui_gui_test.exe"
SLEEP = "KeDelayExecutionThread"
GDI_EVENT = "Microsoft-Windows-Win32k/GdiHandleOperation/"
_STACK_FRAMES = 25
_GDI_FRAMES = 60
_HANDLE_BITS = 0xFFFF_FFFF
# Dumped trace around each stall and drift; the mark search's piece and its bound.
MARGIN_US = 1_000_000
MARK_CHUNK_US = 5_000_000
MARK_SEARCH_US = 30_000_000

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
    forms: dict[str, int] = dataclasses.field(default_factory=dict)  # GPU wait time by form
    # Each subtracted part of a wait counted by its readier, with its time inside the stall.
    parts: list[tuple[SwitchIn, Part, int]] = dataclasses.field(default_factory=list)
    top_chain: Chain | None = None
    chains_off: bool = False  # readier-counted waits not subtracted

    @property
    def chained(self) -> int:
        return sum(time for _, _, time in self.parts)

    @property
    def passed(self) -> bool:
        return self.remainder <= LIMIT_US


def read_stall_file(lines: Iterable[str]) -> StallFile:
    """The first mark by process and UI thread id, the stalls and the drifts, from the lines."""
    data = StallFile({}, [], [])
    for line in lines:
        fields = line.rstrip("\r\n").split("\t")
        if fields[0] == "mark" and len(fields) == 6:
            data.marks.setdefault((int(fields[2]), int(fields[3])),
                                  Mark(int(fields[3]), int(fields[4]), int(fields[5])))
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
    return read_threads(lines, {tid}).switches.get(tid, [])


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


def clock_offset(switches: list[SwitchIn], mark: Mark) -> int | None:
    """Trace time minus steady-clock time, from the mark's Sleep; None when it is not found."""
    length = mark.end - mark.start
    sleeps = [s for s in switches
              if s.off_cpu * 2 >= length and any(f.endswith(SLEEP) for f in s.stack)]
    if not sleeps:
        return None
    best = min(sleeps, key=lambda s: abs(s.off_cpu - length))
    return best.wait[0] - mark.start


def _overlap(a: Span, b: Span) -> int:
    return max(0, min(a[1], b[1]) - max(a[0], b[0]))


def _outside(part: Span, span: Span, shows: list[Span]) -> int:
    """The time of `part` inside `span` and outside the left-out `shows`."""
    inside = (max(part[0], span[0]), min(part[1], span[1]))
    if inside[1] <= inside[0]:
        return 0
    return inside[1] - inside[0] - sum(_overlap(inside, show) for show in shows)


def attribute(stall: Stall, switches: list[SwitchIn], offset: int,
              chain: Callable[[SwitchIn], Chain] | None = None, chains_off: bool = False) -> Result:
    """`stall` less its GPU waits outside its left-out spans, with `offset` into trace time;
    `chain` gives the subtracted parts of each other wait (gui_stalls_chain.follow), not
    subtracted with `chains_off`."""
    span = (stall.start + offset, stall.end + offset)
    shows = [(first + offset, last + offset) for first, last in stall.shows]
    gpu = 0
    forms: dict[str, int] = {}
    top: SwitchIn | None = None
    top_off_cpu = 0
    top_chain: Chain | None = None
    parts: list[tuple[SwitchIn, Part, int]] = []
    for switch in switches:
        outside = _outside(switch.wait, span, shows)
        if outside <= 0:
            continue
        form = gpu_wait_form(switch)
        if form is not None:
            gpu += outside
            forms[form] = forms.get(form, 0) + outside
            continue
        found = chain(switch) if chain else None
        for part in found.parts if found is not None and not chains_off else []:
            time = _outside(part.span, span, shows)
            if time > 0:
                parts.append((switch, part, time))
                forms[part.form] = forms.get(part.form, 0) + time
                outside -= time
                gpu += time
        if outside > top_off_cpu:
            top, top_off_cpu, top_chain = switch, outside, found
    remainder = (stall.end - stall.start) - stall.shown - gpu
    return Result(stall, gpu, remainder, top, top_off_cpu, forms, parts, top_chain, chains_off)


def blocking_frames(switch: SwitchIn) -> str:
    """The blocking stack without the stack walk's frames, innermost first."""
    return " < ".join(inner_frames(switch.stack)[:_STACK_FRAMES])


def _ms(us: int) -> str:
    return f"{us / 1000:.1f}"


def describe(result: Result) -> list[str]:
    """The stall's line, its GPU wait time by form and each chained wait's readiers, and for a
    failure the longest other wait's stack and readier."""
    stall = result.stall
    ms = _ms
    lines = [
        f"{'PASS' if result.passed else 'FAIL'} {stall.test} pid {stall.pid} tid {stall.tid} "
        f"{stall.task}: {ms(stall.end - stall.start)} ms, left out {ms(stall.shown)} ms, "
        f"GPU wait {ms(result.gpu)} ms, remainder {ms(result.remainder)} ms"]
    forms = [f"{form} {ms(result.forms[form])} ms" for form in FORMS
             if result.forms.get(form, 0) > 0]
    if forms:
        lines.append(f"  GPU waits: {', '.join(forms)}")
        lines.extend(chained_lines(result.parts))
    if not result.passed:
        if result.top is None:
            lines.append("  no wait in the remainder: on CPU")
        else:
            lines.append(f"  top blocking stack, {ms(result.top_off_cpu)} ms off CPU: "
                         f"{blocking_frames(result.top)}")
            top_chain = result.top_chain
            if top_chain is not None:
                verdict = ("dropped events not ruled out" if result.chains_off and top_chain.parts
                           else top_chain.verdict)
                lines.append(f"  {verdict}, not subtracted: {describe_chain(top_chain)}")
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
    return "WPR dropped event count unknown" if dropped is None else f"WPR dropped {dropped} events"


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


class _Dumper:
    """Runs the dumper over trace ranges, keeping the total dumped trace time within `budget`."""

    def __init__(self, run: Runner, etl: Path, work: Path, budget: int | None) -> None:
        self.run, self.etl, self.work, self.budget, self.used = run, etl, work, budget, 0

    def dump(self, name: str, first: int, last: int) -> Path | None:
        """The dump of `first`-`last` in trace microseconds; None when it exceeds the budget."""
        if self.budget is not None and self.used + (last - first) > self.budget:
            return None
        self.used += last - first
        dump = self.work / name
        started = time.monotonic()
        self.run(["-i", str(self.etl), "-tle", "-tti", "-quiet", "-symbols", "-a", "dumper",
                  "-range", str(first), str(last), "-stacktimeshifting", "-add_inline"], dump)
        print(f"dump {dump.name}: {dump.stat().st_size / 2**20:.0f} MB in "
              f"{time.monotonic() - started:.0f} s")
        return dump


def _place(dumper: _Dumper, lifetimes: list[tuple[int, int]], pid: int,
           mark: Mark | None) -> tuple[tuple[int, int], int] | str:
    """The lifetime holding the mark and the clock offset, or why not.

    Dumps each lifetime in MARK_CHUNK_US pieces from its start, at most MARK_SEARCH_US, until one
    holds the mark's Sleep.
    """
    if mark is None:
        return "no clock mark"
    if not lifetimes:
        return "process not in the trace"
    dumps: list[Path] = []
    for first, last in lifetimes:
        for start in range(first, min(last, first + MARK_SEARCH_US), MARK_CHUNK_US):
            dump = dumper.dump(f"dump_{pid}_mark_{start}.csv", start,
                               min(last, start + MARK_CHUNK_US))
            if dump is None:
                return "outside the dumped windows"
            dumps.append(dump)
            offset = clock_offset(switch_ins(_lines(dump), mark.tid), mark)
            if offset is not None:
                for done in dumps:
                    _remove(done)
                return (first, last), offset
    return f"clock mark not in {', '.join(str(dump) for dump in dumps)}"


def windows(stalls: list[Stall], drifts: list[Drift], offset: int,
            lifetime: tuple[int, int]) -> list[tuple[int, int, list[Stall | Drift]]]:
    """The trace ranges to dump: each stall and each drift's guard-to-reading span, MARGIN_US
    wider on both sides and clipped to the lifetime, overlapping ranges merged."""
    spans = sorted([(s.start, s.end, s) for s in stalls]
                   + [(d.guard, d.reading, d) for d in drifts], key=lambda span: span[0])
    merged: list[tuple[int, int, list[Stall | Drift]]] = []
    for start, end, item in spans:
        first = max(lifetime[0], start + offset - MARGIN_US)
        last = min(lifetime[1], end + offset + MARGIN_US)
        if merged and first <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(merged[-1][1], last), merged[-1][2] + [item])
        else:
            merged.append((first, last, [item]))
    return merged


def _unplaced(pid: int, items: Iterable[Stall | Drift], reason: str) -> int:
    """Prints each item with `reason`; the count of stalls."""
    failed = 0
    for item in items:
        if isinstance(item, Stall):
            print(f"FAIL {item.test} pid {pid} {item.task}: not placed: {reason}")
            failed += 1
        else:
            print(f"GDI {item.test} pid {pid}: delta {item.delta}, not listed: {reason}")
    return failed


def check(stall_file: Path, etl: Path, xperf: str, work: Path, run: Runner | None = None,
          dropped: int | None = None, max_seconds: int | None = None) -> int:
    def run_xperf(arguments: list[str], out: Path) -> None:
        _xperf(xperf, arguments, out)

    data = read_stall_file(_lines(stall_file))
    keys = sorted({(s.pid, s.tid) for s in data.stalls} | {(d.pid, d.tid) for d in data.drifts})
    if not keys:
        print(f"no stall or GDI drift in {stall_file}; {_dropped(dropped)}")
        return 0
    run = run or run_xperf
    dumper = _Dumper(run, etl, work, None if max_seconds is None else max_seconds * 1_000_000)
    processes = work / "processes.txt"
    run(["-i", str(etl), "-tle", "-tti", "-quiet", "-a", "process"], processes)
    failed = chained = 0
    chains_off = dropped is None or dropped > 0
    for pid, tid in keys:
        stalls = [s for s in data.stalls if (s.pid, s.tid) == (pid, tid)]
        drifts = [d for d in data.drifts if (d.pid, d.tid) == (pid, tid)]
        placed = _place(dumper, process_ranges(_lines(processes), pid), pid,
                        data.marks.get((pid, tid)))
        if isinstance(placed, str):
            failed += _unplaced(pid, [*stalls, *drifts], placed)
            continue
        lifetime, offset = placed
        for first, last, items in windows(stalls, drifts, offset, lifetime):
            dump = (dumper.dump(f"dump_{pid}_{first}.csv", first, last) if first < last
                    else None)
            if dump is None:
                failed += _unplaced(pid, items, "outside the dumped windows")
                continue
            threads = read_threads(_lines(dump))
            keep = False
            for stall in (item for item in items if isinstance(item, Stall)):
                result = attribute(stall, threads.switches.get(tid, []), offset,
                                   lambda s: follow(threads, pid, tid, s), chains_off)
                for line in describe(result):
                    print(line)
                through_chain = result.passed and result.remainder + result.chained > LIMIT_US
                keep = keep or not result.passed or through_chain
                failed += 0 if result.passed else 1
                chained += int(through_chain)
            in_window = [item for item in items if isinstance(item, Drift)]
            if in_window:
                events = gdi_events(_lines(dump), pid)
                for drift in in_window:
                    for line in describe_drift(drift, events, offset, dropped):
                        print(line)
            if not keep and not in_window:
                _remove(dump)
    print(f"{len(data.stalls) - failed} of {len(data.stalls)} stalls within {LIMIT_US // 1000} ms "
          f"after the left-out time and GPU waits, {chained} only through chained waits; "
          f"GDI drifts: {len(data.drifts)}; {_dropped(dropped)}"
          + ("; waits counted by their readier not subtracted" if chains_off else ""))
    return 1 if failed else 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--stalls", type=Path, required=True)
    parser.add_argument("--etl", type=Path, required=True)
    parser.add_argument("--xperf", required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--dropped", type=int)
    parser.add_argument("--max-seconds", type=int)
    arguments = parser.parse_args(argv)
    try:
        return check(arguments.stalls, arguments.etl, arguments.xperf, arguments.work,
                     dropped=arguments.dropped, max_seconds=arguments.max_seconds)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"error: {error}")
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
