"""Tests of gui_stalls_chain.py and its use in gui_stalls.py (test/fixtures/gui_stalls).

dump_2780.txt: the UI thread (tid 11580) of a GUI test whose lower pane task stalled 524.5 ms, 468.7
ms of it waiting for the GDI semaphore under GreLockVisRgn in SetWindowPos; the ReadyThread row
before the switch-in names dwm.exe (1516) tid 1592 releasing it from its composition thread. Other
threads' rows are mock rows in the dumper's format. Run: python scripts/gui_stalls_chain_test.py
"""

import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import gui_stalls  # noqa: E402
import gui_stalls_chain as chain  # noqa: E402
from gui_stalls_test import timed  # noqa: E402

FIXTURE = Path(__file__).resolve().parent.parent / "test/fixtures/gui_stalls/dump_2780.txt"
PID, TID = 2780, 11580
SWITCH_IN = 396374316
WAIT = (SWITCH_IN - 468654, SWITCH_IN)
# The stall as the run's clock offset placed it in trace time.
LOWER_PANE = (395903800, 396428340)
DWM_READY = "dwm.exe (1516),       1592, qi_ui_gui_test.exe (2780)"
FLUSH = ["dxgmms2.sys!VidSchFlushDevice", "dxgkrnl.sys!DxgkCddSyncGPUAccess"]
LOCK = ["ntoskrnl.exe!ExpWaitForResource", "win32kbase.sys!EnterCrit"]
# The releasing stack of a GPU completion DPC.
GPU_DPC = ["dxgkrnl.sys!DxgkNotifyDpcCB", "ntoskrnl.exe!KiRetireDpcList"]


def fixture() -> str:
    return FIXTURE.read_text(encoding="latin-1")


def switch(time: int, off_cpu: int, tid: int, frames: list[str],
           process: str = "dwm.exe (1516)") -> str:
    """A CSwitch row switching `tid` in, then its Stack rows."""
    rows = f"CSwitch, {time}, {process}, {tid}, 11, -1, {off_cpu}, 0, Idle (0), 0\n"
    return rows + "".join(f"Stack, {time}, {tid}, {n}, 0x0, {frame}\n"
                          for n, frame in enumerate(frames, 1))


def ready(time: int, process: str, tid: int, readied: int, frames: list[str]) -> str:
    """A ReadyThread row in which `tid` readies `readied`, then its Stack rows."""
    rows = (f"ReadyThread, {time}, {process}, {tid}, qi_ui_gui_test.exe (2780), {readied}, "
            "Unwait, 1, 4, \n")
    return rows + "".join(f"Stack, {time}, {tid}, {n}, 0x0, {frame}\n"
                          for n, frame in enumerate(frames, 1))


def follow(text: str) -> chain.Chain:
    threads = chain.read_threads(text.splitlines(keepends=True))
    (ui,) = [s for s in threads.switches[TID] if s.off_cpu == 468654]
    return chain.follow(threads, PID, TID, ui)


def without_ready(text: str) -> str:
    """The rows less the ReadyThread row and its Stack rows."""
    lines = text.splitlines(keepends=True)
    start = next(i for i, line in enumerate(lines) if DWM_READY in line)
    end = next(i for i in range(start + 1, len(lines)) if not lines[i].lstrip().startswith("Stack"))
    return "".join(lines[:start] + lines[end:])


class ReadierTest(unittest.TestCase):
    def test_reads_the_ready_thread_row_and_its_releasing_stack(self) -> None:
        threads = chain.read_threads(fixture().splitlines(keepends=True))
        found = chain.readier(threads, TID, WAIT)
        assert found is not None
        self.assertEqual((found.time, found.process, found.pid, found.tid),
                         (396374178, "dwm.exe", 1516, 1592))
        self.assertEqual(len(found.stack), 27)
        self.assertEqual(found.stack[1], "win32kbase.sys!GreReleaseSemaphoreExclusiveInternal")
        # The CSwitch rows keep their stacks: the ReadyThread row ends none of them.
        self.assertEqual(len(threads.switches[TID][0].stack), 74)

    def test_the_readier_is_the_last_ready_thread_row_inside_the_wait(self) -> None:
        rows = (ready(WAIT[0] - 1, "a.exe (1)", 1, TID, [])
                + ready(WAIT[0], "b.exe (2)", 2, TID, [])
                + ready(WAIT[1], "c.exe (3)", 3, TID, [])
                + ready(WAIT[1] + 1, "d.exe (4)", 4, TID, []))
        threads = chain.read_threads(rows.splitlines())
        self.assertEqual(chain.readier(threads, TID, WAIT).tid, 3)
        self.assertEqual(chain.readier(threads, TID, (WAIT[0], WAIT[1] - 1)).tid, 2)
        self.assertIsNone(chain.readier(threads, TID, (0, WAIT[0] - 2)))


class FollowTest(unittest.TestCase):
    def test_a_lock_wait_readied_by_another_processs_graphics_code_is_system_graphics(self) -> None:
        found = follow(fixture())
        self.assertEqual(found.form, "system graphics")
        self.assertEqual([r.tid for r in found.readiers], [1592])
        self.assertTrue(chain.describe_chain(found).startswith(
            "readied by dwm.exe(1516) tid 1592: "
            "ntoskrnl.exe!ExReleaseResourceAndLeaveCriticalRegion < "
            "win32kbase.sys!GreReleaseSemaphoreExclusiveInternal < "))

    def test_a_lock_wait_readied_by_a_thread_in_a_flush_is_a_chained_flush(self) -> None:
        # The readier waited 100 ms in a flush inside the UI thread's wait.
        found = follow(fixture() + switch(WAIT[1] - 200_000, 100_000, 1592, FLUSH)
                       + ready(WAIT[1] - 200_010, "System (4)", 0, 1592, GPU_DPC))
        self.assertEqual(found.form, "chained flush")
        # Its flush outside the UI thread's wait does not count.
        found = follow(fixture() + switch(WAIT[0] - 1, 100_000, 1592, FLUSH))
        self.assertEqual(found.form, "system graphics")

    def test_a_lock_wait_readied_by_a_thread_of_the_test_process_is_not_subtracted(self) -> None:
        found = follow(fixture().replace(DWM_READY, DWM_READY.replace(
            "dwm.exe (1516)", "qi_ui_gui_test.exe (2780)", 1)))
        self.assertIsNone(found.form)
        self.assertEqual(found.verdict, "test process")

    def test_another_processs_readier_outside_graphics_code_is_not_subtracted(self) -> None:
        threads = chain.Threads({}, {TID: [chain.Ready(WAIT[1], "svc.exe", 9, 10,
                                                       ["ntoskrnl.exe!KeSetEvent"])]})
        wait = chain.SwitchIn(WAIT[1], WAIT[1] - WAIT[0], list(LOCK))
        found = chain.follow(threads, PID, TID, wait)
        self.assertIsNone(found.form)
        self.assertEqual(found.verdict, "not graphics code")
        # The same wait outside a lock or surface is not followed.
        wait.stack = ["ntoskrnl.exe!KeWaitForSingleObject", "mock.dll!Wait"]
        found = chain.follow(threads, PID, TID, wait)
        self.assertEqual((found.readiers, found.verdict), ([], "not a lock or surface wait"))
        self.assertEqual(chain.describe_chain(found), "not followed")

    def test_a_dpc_with_a_graphics_kernel_frame_is_a_gpu_completion(self) -> None:
        # Readied in a DPC that interrupted a test-process thread: the stack decides.
        dpc = ready(WAIT[1] - 10, "qi_ui_gui_test.exe (2780)", 77, TID,
                    ["ntoskrnl.exe!KeSetEvent", "dxgkrnl.sys!DxgkNotifyDpcCB",
                     "ntoskrnl.exe!KiExecuteAllDpcs"]).replace("4, \n", "4, True\n", 1)
        found = follow(without_ready(fixture()) + dpc)
        self.assertEqual(found.form, "GPU completion (DPC)")
        self.assertEqual(chain.describe_chain(found),
                         "readied by a DPC in qi_ui_gui_test.exe(2780) tid 77: "
                         "ntoskrnl.exe!KeSetEvent < dxgkrnl.sys!DxgkNotifyDpcCB")
        # With InDPC blank, the dispatcher frame still makes it a DPC.
        found = follow(without_ready(fixture()) + dpc.replace("4, True\n", "4, \n"))
        self.assertEqual(found.form, "GPU completion (DPC)")
        # Without either, it is the test process's own thread.
        found = follow(without_ready(fixture()) + dpc.replace("4, True\n", "4, \n").replace(
            "ntoskrnl.exe!KiExecuteAllDpcs", "mock.dll!Caller"))
        self.assertEqual((found.form, found.verdict), (None, "test process"))

    def test_a_dpc_is_classified_by_the_frames_above_the_dispatcher(self) -> None:
        # A timer DPC interrupting dwm's thread in dxgkrnl (scenario C), and the same row with
        # InDPC blank and the interrupted thread in win32k (scenario D).
        frames = ["ntoskrnl.exe!KiTimerExpiration", "ntoskrnl.exe!KiRetireDpcList",
                  "ntoskrnl.exe!KiInterruptDispatchNoLockNoEtw", "dxgkrnl.sys!DxgkPresent"]
        row = ready(WAIT[1] - 100, "dwm.exe (1516)", 1592, TID, frames)
        found = follow(without_ready(fixture()) + row.replace("4, \n", "4, 1\n", 1))
        self.assertEqual((found.form, found.verdict), (None, "DPC, not graphics code"))
        found = follow(without_ready(fixture())
                       + row.replace("dxgkrnl.sys!DxgkPresent", "win32kfull.sys!xxxMock"))
        self.assertEqual((found.form, found.verdict), (None, "DPC, not graphics code"))

    def test_a_dpc_outside_the_graphics_kernel_is_not_subtracted(self) -> None:
        # dwm interrupted by a timer DPC: neither dwm's process nor its stack frames count.
        dpc = ready(WAIT[1] - 10, "dwm.exe (1516)", 1592, TID,
                    ["ntoskrnl.exe!KiTimerExpiration", "ntoskrnl.exe!KiExecuteAllDpcs",
                     "win32kfull.sys!Mock"]).replace("4, \n", "4, True\n", 1)
        found = follow(without_ready(fixture()) + dpc)
        self.assertEqual((found.form, found.verdict), (None, "DPC, not graphics code"))

    def test_a_wait_with_no_ready_thread_row_is_not_subtracted(self) -> None:
        found = follow(without_ready(fixture()))
        self.assertIsNone(found.form)
        self.assertEqual(found.verdict, "no ReadyThread row")
        self.assertEqual(chain.describe_chain(found), "no ReadyThread row in the wait")

    def test_a_readier_in_a_lock_wait_is_followed_to_its_own_readier(self) -> None:
        # The UI thread readied by test-process thread 500, which waited for the USER lock until
        # dwm's thread 1592 released it.
        rows = (without_ready(fixture())
                + ready(WAIT[1] - 10, "qi_ui_gui_test.exe (2780)", 500, TID, ["mock.dll!Release"])
                + switch(WAIT[1] - 20, 300_000, 500, LOCK, "qi_ui_gui_test.exe (2780)")
                + ready(WAIT[1] - 30, "dwm.exe (1516)", 1592, 500,
                        ["win32kbase.sys!LeaveCrit", "dwmcore.dll!CComposition::PreRender"]))
        found = follow(rows)
        self.assertEqual(found.form, "system graphics")
        self.assertEqual([r.tid for r in found.readiers], [500, 1592])
        self.assertEqual(chain.describe_chain(found),
                         "readied by qi_ui_gui_test.exe(2780) tid 500, in a lock wait readied by "
                         "dwm.exe(1516) tid 1592: win32kbase.sys!LeaveCrit < "
                         "dwmcore.dll!CComposition::PreRender")
        # Thread 500 waiting outside a lock is not followed.
        found = follow(rows.replace("ntoskrnl.exe!ExpWaitForResource", "mock.dll!Wait")
                       .replace("win32kbase.sys!EnterCrit", "mock.dll!Enter"))
        self.assertEqual((found.form, found.verdict), (None, "test process"))

    def test_a_chain_stops_at_three_readiers(self) -> None:
        # Threads 1, 2 and 3 of another process each wait for a lock that the next releases; a
        # DPC, the fourth readier, ends thread 3's wait.
        def readies(tid: int, time: int, dpc: bool = False) -> list[chain.Ready]:
            return [chain.Ready(time, "svc.exe", 9, tid, in_dpc=dpc)]

        threads = chain.Threads(
            {1: [chain.SwitchIn(980, 980, list(LOCK))], 2: [chain.SwitchIn(960, 960, list(LOCK))],
             3: [chain.SwitchIn(940, 940, list(LOCK))]},
            {TID: readies(1, 990), 1: readies(2, 970), 2: readies(3, 950),
             3: readies(4, 930, True)})
        found = chain.follow(threads, PID, TID, chain.SwitchIn(1000, 1000, list(LOCK)))
        self.assertEqual([r.tid for r in found.readiers], [1, 2, 3])
        self.assertEqual((found.form, found.verdict), (None, "not graphics code"))
        # With thread 3 waiting in a flush, the third readier ends the chain; each hop clips the
        # window at its readier's release.
        threads.switches[3] = [chain.SwitchIn(940, 940, list(FLUSH))]
        found = chain.follow(threads, PID, TID, chain.SwitchIn(1000, 1000, list(LOCK)))
        self.assertEqual([(p.form, p.span) for p in found.parts], [("chained flush", (0, 940))])


# A 400 ms UI-thread lock wait of mock rows, released 100 us before its switch-in.
UI_END, UI_OFF = 1_000_000, 400_000
UI_START, RELEASE = UI_END - UI_OFF, UI_END - 100
UI = switch(UI_END, UI_OFF, TID, LOCK, "qi_ui_gui_test.exe (2780)")
PLAIN = ["ntoskrnl.exe!KeSetEvent", "app.exe!Work"]
GRAPHICS = ["ntoskrnl.exe!ExReleaseResourceAndLeaveCriticalRegion",
            "win32kbase.sys!GreReleaseSemaphoreExclusiveInternal", "win32kbase.sys!GreUnlockVisRgn"]
TEST_PROCESS = "qi_ui_gui_test.exe (2780)"


def follow_ui(rows: str) -> chain.Chain:
    threads = chain.read_threads((rows + UI).splitlines(keepends=True))
    (ui,) = [s for s in threads.switches[TID] if s.off_cpu == UI_OFF]
    return chain.follow(threads, PID, TID, ui)


def spans(found: chain.Chain) -> list[tuple[str, tuple[int, int]]]:
    return [(part.form, part.span) for part in found.parts]


class RuleTest(unittest.TestCase):
    def test_only_the_readiers_gpu_wait_overlapping_the_wait_is_subtracted(self) -> None:
        # Scenario A: a 20 us flush ending 10 us into the wait; the rest is not graphics code.
        found = follow_ui(switch(UI_START + 10, 20, 77, FLUSH, "app.exe (900)")
                          + ready(UI_START + 5, "System (4)", 0, 77, GPU_DPC)
                          + ready(RELEASE, "app.exe (900)", 77, TID, PLAIN))
        self.assertEqual(spans(found), [("chained flush", (UI_START, UI_START + 10))])
        self.assertEqual(found.verdict, "not graphics code")

    def test_a_gpu_wait_ending_after_the_release_does_not_count(self) -> None:
        # Scenarios B and B2: the readier enters a flush after readying the UI thread.
        for process, verdict in (("app.exe (900)", "not graphics code"),
                                 (TEST_PROCESS, "test process")):
            found = follow_ui(ready(RELEASE, process, 77, TID, PLAIN)
                              + switch(UI_END + 50, 140, 77, FLUSH, process))
            self.assertEqual((found.parts, found.verdict), ([], verdict))

    def test_the_rest_of_a_chained_wait_is_classified_by_the_release(self) -> None:
        # dwm in a 100 ms flush inside the wait, then releasing the GDI semaphore.
        found = follow_ui(switch(UI_START + 200_000, 100_000, 1592, FLUSH)
                          + ready(UI_START + 199_990, "System (4)", 0, 1592, GPU_DPC)
                          + ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS))
        self.assertEqual(spans(found), [("chained flush", (UI_START + 100_000, UI_START + 200_000)),
                                        ("system graphics", (UI_START, UI_START + 100_000)),
                                        ("system graphics", (UI_START + 200_000, RELEASE))])
        self.assertEqual(found.parts[0].wait, (UI_START + 100_000, UI_START + 200_000))

    def test_a_user_lock_release_from_a_message_call_is_not_graphics_work(self) -> None:
        # Scenario E: another process releasing the USER lock from NtUserGetQueueStatus.
        found = follow_ui(ready(RELEASE, "msedge.exe (123)", 5, TID, [
            "ntoskrnl.exe!ExReleaseFastResource", "win32kbase.sys!ReleaseUserCriticalSection",
            "win32kfull.sys!NtUserGetQueueStatus", "msedge.dll!Pump"]))
        self.assertEqual((found.parts, found.verdict), ([], "not graphics code"))

    def test_graphics_work_is_decided_by_the_innermost_graphics_or_user_frame(self) -> None:
        cases = [
            (GRAPHICS, True),
            (["win32kbase.sys!ReleaseUserCriticalSection", "win32kbase.sys!NtUserReleaseDC",
              "win32k.sys!NtUserReleaseDC", "conhost.exe!GdiEngine::EndPaint"], False),
            (["win32kfull.sys!DEVLOCKBLTOBJ::bDisposeTrgDco", "win32kfull.sys!GrepBitBltImpl"],
             True),
            (["win32kbase.sys!LeaveCrit", "win32kfull.sys!RawInputThread"], False),
            (["win32kbase.sys!LeaveCrit", "win32kfull.sys!xxxRealInternalGetMessage",
              "dwmcore.dll!CComposition::PreRender"], False),
            (["ntoskrnl.exe!KeReleaseSemaphore", "cdd.dll!CStagingPool::GetGdiSurface"], True),
            (["win32kfull.sys!SpriteMock"], True),
            (["win32kfull.sys!CSpriteMock::Update"], False),
            (["dxgmms2.sys!VidSchiMock"], True),
            (["udwm.dll!CMock"], True),
            (["win32kbase.sys!LeaveCrit", "app.exe!Work"], False),
        ]
        for stack, expected in cases:
            self.assertEqual(chain.graphics_work(stack), expected, stack)

    def test_a_lock_hop_back_to_the_stalled_process_is_a_cycle(self) -> None:
        # Test-process thread 77 waited for a lock that the UI thread itself, then test-process
        # thread 500, released.
        rows = (ready(RELEASE, TEST_PROCESS, 77, TID, PLAIN)
                + switch(RELEASE - 10, 300_000, 77, LOCK, TEST_PROCESS))
        for readier in (TID, 500):
            found = follow_ui(rows + ready(RELEASE - 20, TEST_PROCESS, readier, 77, GRAPHICS))
            self.assertEqual((found.parts, found.verdict),
                             ([], "cycle: a lock hop back to the test process"))
            self.assertEqual([r.tid for r in found.readiers], [77, readier])

    def test_a_lock_wait_ending_after_the_release_is_not_followed(self) -> None:
        rows = (ready(RELEASE, TEST_PROCESS, 500, TID, PLAIN)
                + switch(RELEASE + 10, 300_000, 500, LOCK, TEST_PROCESS)
                + ready(RELEASE - 30, "dwm.exe (1516)", 1592, 500, GRAPHICS))
        found = follow_ui(rows)
        self.assertEqual((found.parts, found.verdict), ([], "test process"))
        self.assertEqual([r.tid for r in found.readiers], [500])

    def test_a_readier_blocked_on_the_stalled_process_is_not_subtracted(self) -> None:
        # dwm's thread released the semaphore after a wait that test-process thread 500 ended.
        rows = (ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                + switch(RELEASE - 50, 1_000, 1592, ["ntoskrnl.exe!KeWaitForSingleObject"]))
        found = follow_ui(rows + ready(RELEASE - 60, TEST_PROCESS, 500, 1592, PLAIN))
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE - 1_050)),
                                        ("system graphics", (RELEASE - 50, RELEASE))])
        self.assertEqual(found.verdict, "blocked on the test process")
        # The same wait ended by a DPC that interrupted a test-process thread does not count.
        found = follow_ui(rows + ready(RELEASE - 60, TEST_PROCESS, 500, 1592,
                                       ["ntoskrnl.exe!KeSetEvent", "ntoskrnl.exe!KiRetireDpcList"]))
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE))])
        self.assertEqual(found.parts[0].wait, (RELEASE - 1_050, RELEASE - 50))


    def test_every_readier_wait_blocked_on_the_stalled_process_is_left_out(self) -> None:
        # Scenario A: dwm's lock wait early in the window ended by test-process thread 7, then a
        # later sleep ended by a timer DPC; only the rest of the window is classified.
        rows = (ready(UI_START + 290_000, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                + switch(UI_START + 150_000, 140_000, 1592, LOCK)
                + ready(UI_START + 149_000, TEST_PROCESS, 7, 1592, PLAIN)
                + switch(UI_START + 170_000, 10_000, 1592, ["ntoskrnl.exe!KeDelayExecutionThread"])
                + ready(UI_START + 169_000, "System (4)", 0, 1592,
                        ["ntoskrnl.exe!KiTimerExpiration", "ntoskrnl.exe!KiRetireDpcList"]))
        found = follow_ui(rows)
        self.assertEqual(spans(found), [
            ("system graphics", (UI_START, UI_START + 10_000)),
            ("system graphics", (UI_START + 150_000, UI_START + 290_000))])
        self.assertEqual(found.verdict, "blocked on the test process")

    def test_a_lock_hop_through_a_third_process_is_blocked_on_the_stalled_process(self) -> None:
        # dwm waited for a lock that svc's thread 77 released; 77 waited for a lock that
        # test-process thread 7 released.
        rows = (ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                + switch(RELEASE - 10, 300_000, 1592, ["ntoskrnl.exe!KeWaitForSingleObject"])
                + ready(RELEASE - 20, "svc.exe (9)", 77, 1592, PLAIN)
                + switch(RELEASE - 30, 200_000, 77, LOCK, "svc.exe (9)")
                + ready(RELEASE - 40, TEST_PROCESS, 7, 77, PLAIN))
        found = follow_ui(rows)
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE - 300_010)),
                                        ("system graphics", (RELEASE - 10, RELEASE))])
        self.assertEqual(found.verdict, "blocked on the test process")
        # Thread 77 waiting outside a lock is followed too.
        found = follow_ui(rows.replace("ExpWaitForResource", "KeWaitForSingleObject")
                          .replace("win32kbase.sys!EnterCrit", "mock.dll!Wait"))
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE - 300_010)),
                                        ("system graphics", (RELEASE - 10, RELEASE))])

    def test_a_readier_blocked_through_another_dwm_thread_is_not_subtracted(self) -> None:
        # dwm's thread 1592 waited on dwm's thread 1600, whose ALPC wait test-process thread 7
        # ended.
        rows = (ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                + switch(RELEASE - 10, 300_000, 1592, ["ntoskrnl.exe!KeWaitForSingleObject"])
                + ready(RELEASE - 20, "dwm.exe (1516)", 1600, 1592, PLAIN)
                + switch(RELEASE - 30, 200_000, 1600, ["ntoskrnl.exe!AlpcpReceiveMessage"]))
        blocked = [("system graphics", (UI_START, RELEASE - 300_010)),
                   ("system graphics", (RELEASE - 10, RELEASE))]
        found = follow_ui(rows + ready(RELEASE - 40, TEST_PROCESS, 7, 1600, PLAIN))
        self.assertEqual((spans(found), found.verdict), (blocked, "blocked on the test process"))
        # Thread 1600's wait with no ReadyThread row is unresolved.
        self.assertEqual(spans(follow_ui(rows)), blocked)
        # Ended by a GPU completion DPC, or with thread 1600 on CPU, the chain is clean.
        whole = [("system graphics", (UI_START, RELEASE))]
        found = follow_ui(rows + ready(RELEASE - 40, "System (4)", 0, 1600, GPU_DPC))
        self.assertEqual((spans(found), found.verdict), (whole, "time after the release"))
        found = follow_ui(rows.split("CSwitch, " + str(RELEASE - 30))[0])
        self.assertEqual(spans(found), whole)

    def test_a_readiers_wait_with_no_ready_thread_row_is_not_subtracted(self) -> None:
        found = follow_ui(ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                          + switch(RELEASE - 10, 300_000, 1592,
                                   ["ntoskrnl.exe!KeWaitForSingleObject"]))
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE - 300_010)),
                                        ("system graphics", (RELEASE - 10, RELEASE))])
        self.assertEqual(found.verdict, "blocked on the test process")

    def test_two_lock_hops_back_to_the_stalled_process_are_not_subtracted(self) -> None:
        # dwm's lock wait ended by svc's thread 77, whose lock wait svc2's thread 88 ended, whose
        # lock wait test-process thread 7 ended.
        rows = (ready(RELEASE, "dwm.exe (1516)", 1592, TID, GRAPHICS)
                + switch(RELEASE - 10, 300_000, 1592, LOCK)
                + ready(RELEASE - 20, "svc.exe (9)", 77, 1592, PLAIN)
                + switch(RELEASE - 30, 250_000, 77, LOCK, "svc.exe (9)")
                + ready(RELEASE - 40, "svc2.exe (10)", 88, 77, PLAIN)
                + switch(RELEASE - 50, 200_000, 88, LOCK, "svc2.exe (10)"))
        blocked = [("system graphics", (UI_START, RELEASE - 300_010)),
                   ("system graphics", (RELEASE - 10, RELEASE))]
        found = follow_ui(rows + ready(RELEASE - 60, TEST_PROCESS, 7, 88, PLAIN))
        self.assertEqual((spans(found), found.verdict), (blocked, "blocked on the test process"))
        # A fourth readier, past MAX_READIERS, is unresolved.
        found = follow_ui(rows + ready(RELEASE - 60, "svc3.exe (11)", 99, 88, PLAIN))
        self.assertEqual(spans(found), blocked)
        # Ended by a DPC, the chain is clean.
        found = follow_ui(rows + ready(RELEASE - 60, "System (4)", 0, 88, GPU_DPC))
        self.assertEqual(spans(found), [("system graphics", (UI_START, RELEASE))])

    def test_graphics_images_and_anchored_win32k_names(self) -> None:
        # Scenarios D1-D5: a GDI semaphore release by a Gre frame inside a USER API stays graphics
        # work; a USER release in a function naming Redirect, dwm in a USER call and dwmapi are not.
        release = ["ntoskrnl.exe!KiReadyThread", "ntoskrnl.exe!ExReleaseResourceLite"]
        cases = [
            (["win32kbase.sys!GreReleaseSemaphoreInternal", "win32kfull.sys!GreGetBitmapBits",
              "win32kfull.sys!NtUserGetIconInfo"], True),
            (["win32kbase.sys!UserSessionSwitchLeaveCrit", "win32kfull.sys!xxxSleepThread2",
              "win32kfull.sys!NtUserGetMessage"], False),
            (["win32kbase.sys!LeaveCrit", "win32kfull.sys!SetRedirectedWindow",
              "win32kfull.sys!NtUserSetWindowLong"], False),
            (["win32kbase.sys!LeaveCrit", "win32kfull.sys!xxxDwmUpdate",
              "dwmcore.dll!CComposition::Run"], False),
            (["ntoskrnl.exe!AlpcpSignalAndWait", "dwmapi.dll!DwmFlush", "explorer.exe!X"], False),
            (["dwmredir.dll!Mock"], True),
        ]
        for stack, expected in cases:
            self.assertEqual(chain.graphics_work(release + stack), expected, stack)

    def test_a_dpc_without_a_dispatcher_frame_is_not_subtracted(self) -> None:
        # Scenario F: InDPC set, the stack walk holding only the interrupted thread's frames.
        row = ready(RELEASE, "dwm.exe (1516)", 1592, TID,
                    ["ntoskrnl.exe!KeSetEvent", "dxgkrnl.sys!DxgkPresent"])
        found = follow_ui(row.replace("4, \n", "4, 1\n", 1))
        self.assertEqual((found.parts, found.verdict), ([], "DPC, stack not separable"))

    def test_a_wait_with_several_ready_thread_rows_is_not_subtracted(self) -> None:
        # Scenario G: a test-process release, then a graphics DPC row before the switch-in.
        found = follow_ui(ready(UI_START + 100_000, TEST_PROCESS, 7, TID, PLAIN)
                          + ready(RELEASE, "System (4)", 0, TID,
                                  ["dxgkrnl.sys!DpcRoutine", "ntoskrnl.exe!KiRetireDpcList"]))
        self.assertEqual((found.parts, found.verdict), ([], "several ReadyThread rows"))


class AttributeTest(unittest.TestCase):
    def attribute(self, text: str) -> gui_stalls.Result:
        threads = chain.read_threads(text.splitlines(keepends=True))
        stall = gui_stalls.Stall("Mock.Test", PID, TID, "lower pane", *LOWER_PANE, 0, [])
        return gui_stalls.attribute(stall, threads.switches[TID], 0,
                                    lambda s: chain.follow(threads, PID, TID, s))

    def test_the_2780_lock_wait_released_by_dwm_brings_the_lower_pane_under_100_ms(self) -> None:
        result = self.attribute(fixture())
        self.assertTrue(result.passed)
        # Up to dwm's release, 138 us before the switch-in; the ready-queue time stays.
        self.assertEqual((result.gpu, result.chained, result.remainder),
                         (468516, 468516, 524540 - 468516))
        lines = gui_stalls.describe(result)
        self.assertTrue(lines[0].endswith("GPU wait 468.5 ms, remainder 56.0 ms"), lines[0])
        self.assertEqual(lines[1], "  GPU waits: system graphics 468.5 ms")
        self.assertTrue(lines[2].startswith(
            "  system graphics 468.5 ms of a 468.7 ms wait, readied by dwm.exe(1516) tid 1592; "
            "no readier wait in it: ntoskrnl.exe!ExReleaseResourceAndLeaveCriticalRegion"),
            lines[2])
        self.assertEqual(len(lines), 3)

    def test_a_part_inside_a_left_out_span_is_not_subtracted_twice(self) -> None:
        threads = chain.read_threads(fixture().splitlines(keepends=True))
        show = (WAIT[0], WAIT[0] + 100_000)
        stall = gui_stalls.Stall("Mock.Test", PID, TID, "lower pane", *LOWER_PANE, 100_000, [show])
        result = gui_stalls.attribute(stall, threads.switches[TID], 0,
                                      lambda s: chain.follow(threads, PID, TID, s))
        self.assertEqual((result.gpu, result.remainder),
                         (368516, 524540 - 100_000 - 368516))

    def test_a_failure_names_the_readier_of_its_longest_wait(self) -> None:
        result = self.attribute(fixture().replace(DWM_READY, DWM_READY.replace(
            "dwm.exe (1516)", "qi_ui_gui_test.exe (2780)", 1)))
        self.assertFalse(result.passed)
        lines = gui_stalls.describe(result)
        self.assertIn("GPU wait 0.0 ms, remainder 524.5 ms", lines[0])
        self.assertTrue(lines[1].startswith("  top blocking stack, 468.7 ms off CPU: "))
        self.assertTrue(lines[2].startswith(
            "  test process, not subtracted: readied by qi_ui_gui_test.exe(2780) tid 1592: "),
            lines[2])
        no_row = gui_stalls.describe(self.attribute(without_ready(fixture())))
        self.assertEqual(no_row[2], "  no ReadyThread row, not subtracted: no ReadyThread row in "
                                    "the wait")


class CheckTest(unittest.TestCase):
    def check(self, dropped: int | None) -> tuple[int, str, list[str]]:
        """gui_stalls.check over the fixture: the exit code, the output and the dumps kept."""
        # The fixture moved so the UI thread's switch-in is at 19.5 s; steady clock 0 is trace
        # time 18_000_000, placed by the mark's Sleep.
        shift = 19_500_000 - SWITCH_IN
        start, end = (time + shift - 18_000_000 for time in LOWER_PANE)
        dump = (switch(18_030_000, 30_000, TID, ["ntoskrnl.exe!KeDelayExecutionThread"],
                       "qi_ui_gui_test.exe (2780)")
                + timed(fixture(), lambda t: t + shift))
        processes = "  1000, 999999999, Process, 0X1, qi_ui_gui_test.exe (2780)\n"
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            stalls = work / "stalls.txt"
            stalls.write_text(f"mark\tMock.Test\t{PID}\t{TID}\t0\t30000\n"
                              f"stall\tMock.Test\t{PID}\t{TID}\tlower pane\t{start}\t{end}\t0\t-\n",
                              encoding="ascii")

            def run(arguments: list[str], out: Path) -> None:
                if "process" in arguments:
                    out.write_text(processes, encoding="latin-1")
                    return
                at = arguments.index("-range")
                first, last = int(arguments[at + 1]), int(arguments[at + 2])
                out.write_text(timed(dump, lambda t: t if first <= t <= last else None),
                               encoding="latin-1")

            output = StringIO()
            with redirect_stdout(output):
                code = gui_stalls.check(stalls, work / "gui.etl", "xperf", work, run, dropped)
            kept = sorted(path.name for path in work.glob("dump_*"))
        return code, output.getvalue(), kept

    def test_the_summary_counts_the_stalls_passed_only_through_chained_waits(self) -> None:
        code, output, kept = self.check(0)
        self.assertEqual(code, 0, output)
        self.assertIn("  GPU waits: system graphics 468.5 ms\n", output)
        self.assertIn("1 of 1 stalls within 100 ms after the left-out time and GPU waits, 1 only "
                      "through chained waits;", output)
        # A stall passing only through chained waits keeps its dump, as a drift does.
        self.assertEqual(kept, ["dump_2780_18029484.csv"])

    def test_with_events_dropped_no_wait_counts_by_its_readier(self) -> None:
        code, output, kept = self.check(5)
        self.assertEqual(code, 1, output)
        self.assertIn("GPU wait 0.0 ms, remainder 524.5 ms", output)
        self.assertIn("  dropped events not ruled out, not subtracted: readied by dwm.exe(1516) "
                      "tid 1592: ",
                      output)
        self.assertTrue(output.rstrip().endswith(
            "WPR dropped 5 events; waits counted by their readier not subtracted"), output)
        self.assertEqual(kept, ["dump_2780_18029484.csv"])

    def test_without_a_dropped_count_no_wait_counts_by_its_readier(self) -> None:
        code, output, _ = self.check(None)
        self.assertEqual(code, 1, output)
        self.assertTrue(output.rstrip().endswith(
            "WPR dropped event count unknown; waits counted by their readier not subtracted"),
            output)


if __name__ == "__main__":
    unittest.main()
