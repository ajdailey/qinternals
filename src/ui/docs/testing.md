# Testing

The GUI test fixture of [`ui`](../README.md), its checks and what each test guards.

The executables and their lanes are in [the README](../README.md#testing).

`GuiTest` builds an `App` over the real shell services in a temporary portable folder with a fake
launcher, the real process service over mock processes (`MockSystem`, with one disk and one hardware
adapter, whose ambient timer a test starts when it needs one), the real network service
(`CountingNetwork`, which counts the calls a hidden tab must not make and, after
`RecordArrangements`, keeps each arrangement's rows), the real counters services over scripted
sources that start no session (`CountingCounters`, `CountingDiskCounters`: elevated as
`set_elevated` says, one event per session, the starts and each list's `Count` calls counted), and an `Enricher` over fake
files (`FakeFiles`), so no test asks a certificate server. It runs `ProbeUi` on an I/O worker and
opens the window from a dispatched task, both as `RunProgram` does, and pumps until the controls
have their accessible names and the window holds icons of its DPI's side.

Every `GuiTest` test runs under `ModalStackingCheck`: a `WH_CALLWNDPROCRET` hook on the UI thread
records, inside the show, a top-level window shown while a modal is visible and not owned by an
innermost one, and at the end a visible disabled window with no visible, enabled window it owns.

## Stall check

Every `GuiTest` test fails on a UI task over 100 ms, so window creation and every switch task are
timed. In the gate's traced GUI lane the `gui-stalls` step decides instead, leaving out the time the
UI thread waited for the GPU: [Stall check](stall-check.md).

## GDI and USER counts

A count test pumps until the window is at rest (`SettleGdi`), does its switches, settles again and
asserts that neither count moved: [GDI and USER counts](gdi-user-counts.md).

## Pixel checks

Pixel checks read `CapturedWindow`: the pending paints run, then `BitBlt` copies the window DC, so
the check reads what `WM_NCPAINT` and `WM_PAINT` drew. Do not use `PrintWindow` with
`PW_RENDERFULLCONTENT`: it returned a black bitmap in the test process (measured on build 26300).
That the copy reads the window's DWM redirection surface, whatever covers the window on the screen,
is assumed, not measured.

## Tests

| Test | Guards |
|---|---|
| `Win32DispatcherTest` | Task order, the drain budget and `Close`; what counts as a stall, with planted 150 ms tasks (a posted task's name and its spans, longest first with `other`, in its stall record and WARN line; a span outside a task or directly inside a first show records nothing) and slow, nested and repeated first shows; a `Defer` on a full message queue, an `After` without a timer and a throwing window message; `PumpEach` seeing a value that `Pump`, which checks once the queue is empty, misses |
| `GuiThreadCalibrationTest` | A Workers I/O thread's first `PostMessageW` makes it a GUI thread with USER +1 and GDI 0, the cost `CountsGuard::ExpectFlat` excuses per pool thread that became or started as a GUI thread |
| `DialogTest` | A throw from `OnClosing` or `OnCreate` leaves no disabled owner, no registered modal and no GDI or USER object |
| `ModalShellsTest` | The owner and the waits; `ModalStackingCheck` reports planted violations |
| `ProgramTest` | A start-up that throws ends `RunProgram` with 1 and the reason on stderr; `SeDebugPrivilege` is enabled before it |
| `MainWindowTest` | The window, its dialogs, the busy cursor, the icon cache swap and the three ways to end; a stall in `WM_CREATE` is counted (planted); GDI and USER counts. Not covered, both destroying an icon cache on the worker: a result the closed dispatcher drops, and a build stopped at `Quit` after it constructed its cache |
| `MainWindowMenuTest` | Every menu command has an icon, in pop-ups of the default style, which draws it and a check item's state |
| `MainWindowLayoutTest` | A DPI change invalidates the strip the page uncovers |
| `ToolbarTest` | Icon-only buttons of one size in both themes and at 1.5 times the DPI (a synthetic `WM_DPICHANGED`); the tips |
| `ExplorerLauncherTest` | The launcher by elevation; what an elevated run opens has the desktop's rights (skipped in a run that is not elevated), through a mock URL scheme registered for this user and removed; a path that cannot be quoted is refused |
| `ElevationBannerTest` | The banner by elevation; one whose buttons cannot be made takes no place |
| `WindowFocusTest` | The focus across activation, tabs and a disabled page |
| `ProcessesTabTest` | Rows and cell texts, sort, filter, pause, selection, shortcuts and a hidden tab |
| `HandlesTabTest` | Over the real handle service: a search finding this process's file by name; Cancel; a refused pattern's reason as typed; a theme switch with rows shown; GDI and USER counts over 50 tab switches with rows shown; two searches with Unnamed and an Auto-refresh over the whole system with no UI task over 100 ms; Find Handle or DLL; the lower pane following the selection and hidden by Show Lower Pane; the three context menus held open 150 ms, with Copy Name and Show Handles chosen, the menu key's menu, and GDI and USER counts; a sorted list's top row and selection across a replacement; the page at the window's least size under the elevation banner; the selection kept across two sorts, a Refresh and an Auto-refresh; no lower-pane query while minimized; both handle views made after the first show (a hook refuses every search page and pane while the window is hidden), in a theme set before |
| `SearchTabOpenTest` | The first selection of the Handles or Modules tab lays the page out once, in the Processes page's place and the window's font, and moves no other part of the window; the focus in Find comes in a task of its own, and a tab switch, a disabled window or the end of the window drops it |
| `WindowMovesTest` | Children placed in one step; a child that is gone is left out, without a USER object left behind |
| `ModulesTabTest` | Over the real module service: a search finding this process's `ntdll.dll`, with its NT path; Cancel; the filters and a refused pattern; a theme switch with rows shown; GDI and USER counts over 50 tab switches with rows shown; two searches and an Auto-refresh over the whole system, sorted, with no UI task over 100 ms; the Handles tab's Modules button; Copy Path and Open File Location, and which is disabled without a file or for a process not read; a sorted list's top row and selection across a replacement; the page at the window's least size under the elevation banner; the reasons of processes not read; "pinned"; a row's description with its mapped file and why Verified is empty; the lower pane switched between Handles and Modules across selection changes, with only the view shown querying; Show Modules; a theme set before a view is made |
| `NetworkTabTest` | Over the real endpoint tables: 1,000 loopback listeners all listed; a new and a closed row marked for one interval, by pixel, in Light and in Dark, the rows checked after each message (`PumpEach`); no table read, counting, lookup or rows applied while hidden (a resize included) or minimized, and the first rows arranged after a show unmarked; a theme switch with a mark held by the pause; GDI and USER counts over 50 tab switches; population, updates, filter typing and the menu held open with no UI task over 100 ms; Copy and Copy Address; a row's description with its mark and counter reason; the status part as wide as a longer text in a window as wide as the work area; Column Sets disabled on the tab; View > Columns adding and removing columns, saved for the next run, and a header click sorting; a rate cell blank until the first rate is known |
| `SignaturesTest` | Over fake files: the file columns shown, hidden and in both themes; the options, Verified Signer shown from the default layout, and the notice of the servers with its tooltip; an unknown revocation status; Verify Signature on a process and on a module; a sort by Description over more rows than a page; a search of the whole system with Verify, one file unsigned, and with Not verified only, with no UI task over 100 ms; Cancel of one whose checks do not answer; GDI and USER counts over 50 tab switches with verdicts shown; the lower pane's column and its kept widths; the notice in the room of a hidden task button; the task button, its menu and Stop |
| `ProcessesPaintTest` | Every scroll step and update of 2,000 rows paints within 100 ms; an update sends `LVM_SETITEMCOUNT` only for a new row count; GDI and USER counts over 50 theme switches |
| `ProcessesChoicesTest` | Highlight colors, heatmap, columns and their sets, the update interval, CPU and Commit |
| `ProcessesHeaderTest` | Each header's total (the mock disk at 50% on Disk), none on I/O or a hidden column, the totals frozen while paused, the default widths fitting "CPU 100%" and the other widest totals at 100% to 200% scale (each failure prints the needed and available pixels), and a theme switch in both directions with GDI and USER counts flat |
| `ItemTextTest` (default lane, `qi_ui_test`) | A cell's hidden characters as marks, a NUL among them, a long text cut, an item without a buffer |
| `HeaderTextTest` (default lane, `qi_ui_test`) | Each total's text over planted figures, the title alone while unknown or failed, "CPU 100%", "Network 0 Mbps" and the change to whole Mbps at 100 |
| `ProcessesTrafficTest`, `TrafficCellTextTest` | Memory %, Network and Disk in the default layout and the Columns dialog; a rate from each session in its cell; "(administrator)" from an unelevated source; the disk session ending with its column; one network and one disk session over 50 switches between the Processes and Network tabs, GDI and USER counts flat; the cells of every counter status and of Memory %; the shade of Disk in both themes |
| `HighlightDialogTest` | A sample keeps its color in a selected or hot row; the focus on the list |
| `ListThemeTest` | No unfilled column edge under Light after Dark, checked on the columns that end inside the list (at least the first eight, through Disk, or all); the column lines under Dark |
| `ListColumnsTest`, `RedrawPauseTest` | A layout change sends only the messages it needs and paints once |
| `ImageIconCacheTest`, `LoadImageIconTest` | The load limit, the bound, a DPI change or destruction during a load; a path of `MAX_PATH` characters refused; shares and mapped drives refused |
| `RowColorsTest`, `CellTextTest` | Dimmed text's contrast on every fill; a failed query's reason, with `ERROR_INVALID_PARAMETER` read as an exited process only where the open gave it; Start Time in the current zone, a time before 1970 included, blank for 0 |
| `GuiResourcesTest` | The counts equal `GetGuiResources`; another session's process is refused before the call |
| `ThemeTest` | The main window, About and Show Log follow a switch, also the owner a modal disabled; the app-mode read; GDI and USER counts and the icon cache over 50 switches |
| `UiaNamesTest` | The names and row descriptions a UI Automation client reads, also past the sixteenth row, the Handles and Modules tabs' controls and the reasons of rows that lack data; a .NET and a packed row, and why Verified Signer is empty, the option off, the check running and the image path not read; the header items' names with their totals; a planted unnamed button reads empty |
| `UiStringsTest` | Every `IDS_` id loads and is not empty |
| `SymbolsDialogTest` | The menu opens the dialog with the choice in force; Microsoft's Server; OK refusing an `http://` URL and staying open, and saving a choice with the first server's notice; Test failing at once without a symbol engine and reporting in the dialog, the busy count back to 0; a field change clearing the result; Open with a server field the dialog would refuse; a refused cache folder running nothing; a theme switch with the dialog open. No test asks a server |
| `IconSwapsTest` | Disabled, run by name: prints the GDI and USER counts after each of ten icon swaps |
