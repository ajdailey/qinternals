"""Tests of gui_stalls.py over dumper rows cut from gate traces (test/fixtures/gui_stalls).

dump_7032.txt: the UI thread (tid 7112) of a GUI test whose open task stalled 550 ms, waiting
492.2 ms in a GPU allocation; dump_3092.txt: an unstalled open (tid 15264) with one 0.1 ms GPU
allocation wait; dump_4048.txt: the UI thread (tid 9352) of a theme switch that stalled 324.6 ms,
309.1 ms of it in a GDI copy waiting for queued GPU work, rebuilt from an excerpt that kept no
frame addresses (Address 0). GDI handle events and the clock mark's Sleep are mock rows in the
dumper's format. Run: python scripts/gui_stalls_test.py
"""

import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import gui_stalls  # noqa: E402

FIXTURES = Path(__file__).resolve().parent.parent / "test" / "fixtures" / "gui_stalls"
GDI_CREATE = "Microsoft-Windows-Win32k/GdiHandleOperation/CreateHandle"
GDI_DESTROY = "Microsoft-Windows-Win32k/GdiHandleOperation/DestroyHandle"
GDI_TRANSFORM = "Microsoft-Windows-Win32k/GdiHandleOperation/TransformHandle"
GDI_OWNER = "Microsoft-Windows-Win32k/GdiHandleOperation/UpdateHandleOwner"
GDI_HEADER = f"{GDI_CREATE},  TimeStamp,     Process Name ( PID),   ThreadID, CPU\n"


def load(name: str, tid: int) -> list[gui_stalls.SwitchIn]:
    with (FIXTURES / name).open(encoding="latin-1", newline="") as handle:
        return gui_stalls.switch_ins(handle, tid)


def stall(start: int, end: int, shows: list[tuple[int, int]]) -> gui_stalls.Stall:
    shown = sum(last - first for first, last in shows)
    return gui_stalls.Stall("Mock.Test", 1, 1, "open", start, end, shown, shows)


def gdi(kind: str, time: int, handle: str, owner: int = 4048, pid: int = 4048,
        new: str | None = None) -> str:
    """A GDI handle event row as the dumper writes it, then one Stack row."""
    handles = f"{handle}, {new}" if new else handle
    return (f"{kind}, {time}, qi_ui_gui_test.exe ({pid}), 9352, 3, "
            f"{{8c416c79-d49b-4f01-a467-e56d3aa8234c}}, , , , {handles}, 5, 1, {owner}\n"
            f"Stack, {time}, 9352, 1, 0x0, ntoskrnl.exe!EtwpTraceStackWalk\n"
            f"Stack, {time}, 9352, 2, 0x0, comctl32.dll!Mock{time}\n")


def sleep(time: int, off_cpu: int) -> str:
    """The clock mark's Sleep: a UI-thread switch-in under KeDelayExecutionThread."""
    return (f"CSwitch, {time}, qi_ui_gui_test.exe (4048), 9352, 11, -1, {off_cpu}, 0, Idle (0), 0\n"
            f"Stack, {time}, 9352, 1, 0x0, ntoskrnl.exe!KeDelayExecutionThread\n")


class SwitchInTest(unittest.TestCase):
    def test_reads_the_ui_threads_switch_ins_with_their_stacks(self) -> None:
        switches = load("dump_7032.txt", 7112)
        self.assertEqual([s.time for s in switches], [60143096, 60635516, 60638820])
        self.assertEqual(switches[1].off_cpu, 492235)
        self.assertEqual(len(switches[1].stack), 82)
        self.assertEqual(switches[1].stack[10], "dxgmms2.sys!VIDMM_GLOBAL::WaitForFences")
        self.assertEqual(load("dump_7032.txt", 900), [])

    def test_a_ready_thread_row_ends_the_stack_above_it(self) -> None:
        lock = load("dump_7032.txt", 7112)[0]
        self.assertEqual(len(lock.stack), 68)
        self.assertNotIn("ntoskrnl.exe!EtwTraceReadyThread", lock.stack)

    def test_only_waits_for_fences_under_the_allocation_are_gpu_waits(self) -> None:
        lock, fences, other = load("dump_7032.txt", 7112)
        self.assertTrue(gui_stalls.is_gpu_wait(fences))
        # DxgkCddCreateAllocation waiting on a device lock, not on a fence.
        self.assertFalse(gui_stalls.is_gpu_wait(lock))
        self.assertFalse(gui_stalls.is_gpu_wait(other))
        # A fence wait from another caller: only the frames above DxgkCddCreateAllocation.
        self.assertFalse(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, fences.stack[:27])))

    def test_the_wait_must_be_inside_its_caller(self) -> None:
        wait = "dxgmms2.sys!VIDMM_GLOBAL::WaitForFences"
        caller = "dxgkrnl.sys!DxgkCddCreateAllocation"
        self.assertTrue(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, [wait, caller])))
        self.assertFalse(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, [caller, wait])))

    def test_a_flush_under_the_gdi_sync_is_a_gpu_wait(self) -> None:
        (flush,) = load("dump_4048.txt", 9352)
        self.assertEqual(flush.off_cpu, 309133)
        self.assertEqual(len(flush.stack), 101)
        self.assertTrue(gui_stalls.is_gpu_wait(flush))
        # The flush from another caller: only the frames above DxgkCddSyncGPUAccess.
        self.assertFalse(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, flush.stack[:17])))

    def test_a_lock_wait_inside_the_gdi_sync_is_a_gpu_wait(self) -> None:
        lock = ["ntoskrnl.exe!KeWaitForSingleObject", "ntoskrnl.exe!ExpWaitForResource",
                "ntoskrnl.exe!ExAcquireResourceExclusiveLite"]
        sync = ["dxgkrnl.sys!DxgkpCddSyncGPUAccess", "dxgkrnl.sys!DxgkCddSyncGPUAccess"]
        copy = ["cdd.dll!DrvCopyBits", "win32kfull.sys!NtGdiBitBlt"]
        self.assertTrue(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, lock + sync + copy)))
        # The same lock in the copy outside the sync, and the sync's entry alone.
        self.assertFalse(gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, lock + copy)))
        self.assertFalse(
            gui_stalls.is_gpu_wait(gui_stalls.SwitchIn(1, 1, lock + sync[1:] + copy)))


class AttributeTest(unittest.TestCase):
    def test_the_7032_gpu_wait_brings_the_open_under_100_ms(self) -> None:
        result = gui_stalls.attribute(stall(60121328, 60671239, []),
                                      load("dump_7032.txt", 7112), 0)
        self.assertEqual(result.gpu, 492235)
        self.assertEqual(result.remainder, 549911 - 492235)
        self.assertTrue(result.passed)

    def test_the_4048_gpu_flush_brings_the_theme_switch_under_100_ms(self) -> None:
        start = 19096088 - 309133 - 10000
        result = gui_stalls.attribute(stall(start, start + 324600, []),
                                      load("dump_4048.txt", 9352), 0)
        self.assertEqual(result.gpu, 309133)
        self.assertEqual(result.remainder, 324600 - 309133)
        self.assertTrue(result.passed)

    def test_only_the_part_of_a_wait_inside_the_stall_is_subtracted(self) -> None:
        start = 60400000
        result = gui_stalls.attribute(stall(start, 60671239, []), load("dump_7032.txt", 7112), 0)
        self.assertEqual(result.gpu, 60635516 - start)

    def test_a_gpu_wait_inside_a_first_show_is_not_subtracted_twice(self) -> None:
        show = (60142572, 60663275)
        result = gui_stalls.attribute(stall(60121328, 60671239, [show]),
                                      load("dump_7032.txt", 7112), 0)
        self.assertEqual(result.gpu, 0)
        self.assertEqual(result.remainder, 549911 - (show[1] - show[0]))

    def test_a_gpu_wait_inside_a_handler_inside_a_show_is_subtracted_from_both(self) -> None:
        # The open's show (60142572-60663275) less a handler around the 492.2 ms GPU wait: the
        # wait counts in the handler's own stall and in the open, and both subtract it.
        switches = load("dump_7032.txt", 7112)
        wait = switches[1].wait
        handler = (wait[0] - 1000, wait[1] + 1000)
        gaps = [(60142572, handler[0]), (handler[1], 60663275)]
        task = gui_stalls.attribute(stall(60121328, 60671239, gaps), switches, 0)
        self.assertEqual(task.gpu, 492235)
        self.assertEqual(task.remainder, 549911 - sum(b - a for a, b in gaps) - 492235)
        handled = gui_stalls.attribute(stall(handler[0], handler[1], []), switches, 0)
        self.assertEqual(handled.gpu, 492235)
        self.assertTrue(handled.passed)

    def test_the_offset_places_the_stall(self) -> None:
        offset = 60_000_000
        result = gui_stalls.attribute(stall(121328, 671239, []), load("dump_7032.txt", 7112),
                                      offset)
        self.assertEqual(result.gpu, 492235)

    def test_3092_has_no_gpu_wait_to_bring_a_stall_under_100_ms(self) -> None:
        result = gui_stalls.attribute(stall(46345824, 46495824, []),
                                      load("dump_3092.txt", 15264), 0)
        self.assertEqual(result.gpu, 109)
        self.assertEqual(result.remainder, 150000 - 109)
        self.assertFalse(result.passed)
        self.assertIsNotNone(result.top)
        lines = gui_stalls.describe(result)
        self.assertTrue(lines[0].startswith("FAIL Mock.Test pid 1 tid 1 open: 150.0 ms"))
        self.assertIn("top blocking stack", lines[1])
        self.assertNotIn("EtwpTraceStackWalk", lines[1])


class ClockTest(unittest.TestCase):
    def test_the_mark_is_the_sleep_closest_to_its_length(self) -> None:
        sleep_stack = ["ntoskrnl.exe!KiCommitThreadWait", "ntoskrnl.exe!KeDelayExecutionThread"]
        switches = [
            gui_stalls.SwitchIn(1_000_000, 5_000, list(sleep_stack)),
            gui_stalls.SwitchIn(2_000_000, 30_100, list(sleep_stack)),
            gui_stalls.SwitchIn(3_000_000, 30_000, ["ntoskrnl.exe!KeWaitForSingleObject"]),
        ]
        mark = gui_stalls.Mark(1, 500, 30_700)
        self.assertEqual(gui_stalls.clock_offset(switches, mark), 2_000_000 - 30_100 - 500)
        self.assertIsNone(gui_stalls.clock_offset(switches[2:], mark))
        # A Sleep under half the mark's length is another Sleep.
        self.assertIsNone(gui_stalls.clock_offset(switches[:1], mark))


class GdiTest(unittest.TestCase):
    def test_reads_the_processes_events_with_their_stacks(self) -> None:
        lines = (GDI_HEADER + gdi(GDI_CREATE, 100, "0xffffffffb6050e45")
                 + gdi(GDI_CREATE, 110, "0x0000000060080e86", owner=0, pid=8)
                 + gdi(GDI_CREATE, 120, "0x0000000060080e87", owner=4048, pid=8)
                 + gdi(GDI_TRANSFORM, 130, "0x1", new="0x2")).splitlines(keepends=True)
        events = gui_stalls.gdi_events(lines, 4048)
        self.assertEqual([e.time for e in events], [100, 120, 130])
        self.assertEqual(events[0].handle, 0xB6050E45)
        self.assertEqual(events[0].type, "5")
        self.assertEqual(events[0].stack, ["ntoskrnl.exe!EtwpTraceStackWalk",
                                           "comctl32.dll!Mock100"])
        self.assertEqual((events[2].handle, events[2].new_handle), (1, 2))

    def test_keeps_rows_logged_in_the_process_and_later_rows_of_their_handles(self) -> None:
        lines = (gdi(GDI_CREATE, 100, "0x30", owner=0)
                 + gdi(GDI_OWNER, 110, "0x30", owner=4048, pid=8)
                 + gdi(GDI_OWNER, 120, "0x30", owner=0, pid=8)
                 + gdi(GDI_OWNER, 130, "0x31", owner=0, pid=8)).splitlines()
        events = gui_stalls.gdi_events(lines, 4048)
        self.assertEqual([(e.kind, e.time) for e in events],
                         [("CreateHandle", 100), ("UpdateHandleOwner", 110),
                          ("UpdateHandleOwner", 120)])

    def test_lists_the_ownership_changes_inside_the_span(self) -> None:
        lines = (gdi(GDI_CREATE, 50, "0x10") + gdi(GDI_DESTROY, 150, "0x10")
                 + gdi(GDI_CREATE, 100, "0x11") + gdi(GDI_DESTROY, 110, "0x0000000000000011")
                 + gdi(GDI_CREATE, 120, "0x12") + gdi(GDI_TRANSFORM, 130, "0x12", new="0x13")
                 + gdi(GDI_DESTROY, 140, "0x13") + gdi(GDI_CREATE, 160, "0x14")
                 + gdi(GDI_CREATE, 170, "0x15") + gdi(GDI_DESTROY, 300, "0x15")
                 # A public object, then one given to the process and one taken from it.
                 + gdi(GDI_CREATE, 105, "0x16", owner=0)
                 + gdi(GDI_CREATE, 106, "0x17", owner=0) + gdi(GDI_OWNER, 180, "0x17")
                 + gdi(GDI_CREATE, 60, "0x18") + gdi(GDI_OWNER, 190, "0x18", owner=0)
                 # A transform of a handle never seen moves nothing.
                 + gdi(GDI_TRANSFORM, 195, "0x40", new="0x41")).splitlines()
        events = gui_stalls.gdi_events(lines, 4048)
        changes, net = gui_stalls.ownership(events, 4048, (100, 200))
        self.assertEqual([(c.label, c.event.handle) for c in changes],
                         [("destroyed", 0x10), ("created", 0x14), ("created", 0x15),
                          ("moved in", 0x17), ("moved out", 0x18)])
        self.assertEqual(net, 1)
        drift = gui_stalls.Drift("Mock.Test", 4048, 9352, 0, 100, -4)
        report = gui_stalls.describe_drift(drift, events, 100, dropped=7)
        self.assertTrue(report[0].startswith(
            "GDI Mock.Test pid 4048 tid 9352: delta -4, net 1: 2 created, 1 destroyed, "
            "1 moved in, 1 moved out;"), report[0])
        self.assertTrue(report[0].endswith("the trace dropped 7 events: an object can be missing"))
        self.assertEqual(report[1], "  destroyed 0x00000010 type 5 owner 4048 at 150 us: "
                                    "comctl32.dll!Mock150")
        self.assertTrue(report[2].startswith("  created 0x00000014"))

    def test_an_object_first_seen_inside_the_span_counts_by_its_owner(self) -> None:
        # No create in the dump: destroyed while the process's, destroyed while another's, moved
        # in, and moved to a public owner.
        lines = (gdi(GDI_DESTROY, 110, "0x20") + gdi(GDI_DESTROY, 120, "0x21", owner=0)
                 + gdi(GDI_OWNER, 130, "0x22") + gdi(GDI_OWNER, 140, "0x23", owner=0)).splitlines()
        events = gui_stalls.gdi_events(lines, 4048)
        changes, net = gui_stalls.ownership(events, 4048, (100, 200))
        self.assertEqual([(c.label, c.event.handle) for c in changes],
                         [("destroyed", 0x20), ("moved in", 0x22)])
        self.assertEqual(net, 0)

    def test_keeps_later_rows_of_a_transformed_handles_new_value(self) -> None:
        lines = (gdi(GDI_CREATE, 100, "0x50") + gdi(GDI_TRANSFORM, 110, "0x50", new="0x51")
                 + gdi(GDI_OWNER, 120, "0x51", owner=0, pid=8)).splitlines()
        events = gui_stalls.gdi_events(lines, 4048)
        self.assertEqual([(e.kind, e.handle) for e in events],
                         [("CreateHandle", 0x50), ("TransformHandle", 0x50),
                          ("UpdateHandleOwner", 0x51)])


class CheckTest(unittest.TestCase):
    """check() with a fake xperf: the process list and one dump per call."""

    def run_check(self, stall_lines: list[str], processes: str, dump: str,
                  dropped: int | None = None) -> tuple[int, str]:
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            stall_file = work / "stalls.txt"
            stall_file.write_text("".join(stall_lines), encoding="ascii")

            def run(arguments: list[str], out: Path) -> None:
                out.write_text(processes if "process" in arguments else dump, encoding="latin-1")

            output = StringIO()
            with redirect_stdout(output):
                code = gui_stalls.check(stall_file, work / "gui.etl", "xperf", work, run,
                                        dropped)
            self.left = sorted(path.name for path in work.iterdir())
        return code, output.getvalue()

    PROCESSES = ("Start Time, End Time, Process, DataPtr, Process Name ( PID)\n"
                 "  1000, 99999999, Process, 0X1, cmd.exe (4048)\n"
                 "  1000, 99999999, Process, 0X2, qi_ui_gui_test.exe (4048)\n")
    MARK = "mark\tMock.Test\t4048\t9352\t0\t30000\n"
    # Steady clock 0 is trace time 18_000_000: the Sleep's wait starts there.
    STALL = "stall\tMock.Test\t4048\t9352\ttheme dialogs\t776955\t1101555\t0\t-\n"

    def dump(self) -> str:
        fixture = (FIXTURES / "dump_4048.txt").read_text(encoding="latin-1")
        return sleep(18_030_000, 30_000) + fixture

    def test_a_stall_less_its_gpu_flush_passes_and_its_dump_is_deleted(self) -> None:
        code, output = self.run_check([self.MARK, self.STALL], self.PROCESSES, self.dump(), 0)
        self.assertEqual(code, 0, output)
        self.assertIn("PASS Mock.Test pid 4048 tid 9352 theme dialogs: 324.6 ms", output)
        self.assertIn("WPR dropped 0 events", output)
        self.assertIn("GPU wait 309.1 ms", output)
        self.assertNotIn("dump_4048.csv", self.left)

    def test_a_drift_lists_its_objects_and_keeps_the_dump(self) -> None:
        drift = "gdi\tMock.Test\t4048\t9352\t1000000\t1200000\t1\n"
        dump = self.dump() + gdi(GDI_CREATE, 19_100_000, "0x20")
        code, output = self.run_check([self.MARK, drift], self.PROCESSES, dump)
        self.assertEqual(code, 0, output)
        self.assertIn("delta 1, net 1: 1 created, 0 destroyed", output)
        self.assertIn("  created 0x00000020 type 5", output)
        self.assertIn("WPR dropped events not reported", output)
        self.assertIn("dump_4048.csv", self.left)

    def test_a_stall_with_no_mark_fails(self) -> None:
        code, output = self.run_check([self.STALL], self.PROCESSES, self.dump())
        self.assertEqual(code, 1)
        self.assertIn("FAIL Mock.Test pid 4048 theme dialogs: no clock mark", output)

    def test_a_stall_of_a_process_not_in_the_trace_fails(self) -> None:
        processes = "  1000, 99999999, Process, 0X1, cmd.exe (4048)\n"
        code, output = self.run_check([self.MARK, self.STALL], processes, self.dump())
        self.assertEqual(code, 1)
        self.assertIn("process not in the trace", output)

    def test_a_stall_whose_mark_is_not_in_the_dump_fails(self) -> None:
        fixture = (FIXTURES / "dump_4048.txt").read_text(encoding="latin-1")
        code, output = self.run_check([self.MARK, self.STALL], self.PROCESSES, fixture)
        self.assertEqual(code, 1)
        self.assertIn("clock mark not in", output)
        self.assertIn("dump_4048.csv", self.left)


class FileTest(unittest.TestCase):
    def test_reads_marks_stalls_and_drifts(self) -> None:
        data = gui_stalls.read_stall_file([
            "mark\tA.B\t7\t8\t100\t30200\n",
            "stall\tA.B\t7\t8\topen\t40000\t200000\t60000\t50000-110000\n",
            "stall\tA.B\t7\t8\tWM_COMMAND\t300000\t420000\t0\t-\n",
            "gdi\tA.B\t7\t8\t500000\t900000\t-4\n",
        ])
        self.assertEqual(data.marks, {(7, 8): gui_stalls.Mark(8, 100, 30200)})
        self.assertEqual(data.stalls[0].shows, [(50000, 110000)])
        self.assertEqual(data.stalls[1].task, "WM_COMMAND")
        self.assertEqual(data.stalls[1].shows, [])
        self.assertEqual(data.drifts, [gui_stalls.Drift("A.B", 7, 8, 500000, 900000, -4)])
        with self.assertRaises(ValueError):
            gui_stalls.read_stall_file(["stall\ttoo short\n"])

    def test_reads_each_lifetime_of_a_gui_test_process(self) -> None:
        lines = [
            "Start Time,   End Time, Process,            DataPtr,     Process Name ( PID)\n",
            "       MIN,        MAX, Process, 0X0000000000000001,           System (   4)\n",
            "  10000000,   10500000, Process, 0X0000000000000003,          cmd.exe (7032)\n",
            "  60058580,   60745136, Process, 0X0000000000000002, qi_ui_gui_test.exe (7032)\n",
            "  70000000,   70500000, Process, 0X0000000000000004, qi_ui_gui_test.exe (7032)\n",
        ]
        self.assertEqual(gui_stalls.process_ranges(lines, 7032),
                         [(60058580, 60745136), (70000000, 70500000)])
        self.assertEqual(gui_stalls.process_ranges(lines, 4), [])
        self.assertEqual(gui_stalls.process_ranges(lines, 703), [])


if __name__ == "__main__":
    unittest.main()
