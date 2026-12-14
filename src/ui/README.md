# ui

The Win32 views of `qinternals.exe` (layer 9): the main window, the Processes tab with its lower
pane, the Handles tab, the dialogs, the theme, the UI icons, the Win32 dispatcher, `ModalShells` and
the busy cursor. The views render controller state and forward input to the controllers
(`ShellController`, `ProcessesController`, `HandlesController`, `ProcessHandlesController`,
`LogController`, `AboutController`); they decide no enabled state and hold no domain state. A ui
library: the UI-thread bans (`qi/ui_thread_bans.h`) and Semgrep `ui-thread-no-blocking` apply to
every source. It is the one target allowed to link [`ui_native`](../ui_native/README.md).

## Map

| File | Contents |
|---|---|
| `app.h` | `App`: the main window, the controllers and what they share; `ProbeUi`, the start-up probe and loads (icons, fonts, `oleacc.dll`), run on a worker |
| `win32_dispatcher.h` | `Win32Dispatcher`, `UiTask` |
| `window.h`, `dialog.h` | `Window`; `Dialog`, the base of every dialog and owned window |
| `main_window.h` | `MainWindow`, `CommandId` |
| `processes_page.h`, `process_cells.h` | `ProcessesPage`, the Processes tab; its columns and each cell's text |
| `lower_pane.h` | `LowerPane`, the Processes tab's lower pane (Handles) |
| `handles_page.h`, `handle_cells.h` | `HandlesPage`, the Handles tab; both handle lists' columns, cell texts, type icons and the Handle context menu |
| `list_columns.h`, `row_colors.h`, `redraw_pause.h` | The list's columns and colors; `RedrawPause` draws a change of several steps once |
| `processes_dialogs.h`, `column_dialogs.h`, `highlight_dialog.h`, `check_list.h`, `color_chooser.h` | The tab's dialogs; `ColorChooser`, a seam over `ChooseColorW` |
| `elevation_banner.h` | `ElevationBanner`: what an unelevated run lacks |
| `image_icons.h` | `ImageIconCache`: the programs' own icons |
| `accessible_names.h` | `AccessibleNames`: names and row descriptions for screen readers |
| `text_window.h`, `about_dialog.h` | Show Log and Licenses; About |
| `theme.h`, `chrome_paint.h` | `Palette`, `Theme`; what the dark theme paints itself |
| `icons.h`, `metrics.h` | `IconCache` and the window icons; fonts and spacing per DPI |
| `modal_shells.h`, `busy_cursor.h` | `ModalShells`, `BusyCursor` |
| `win32_launcher.h` | `Win32Launcher`, the services' `Launcher` through `ShellExecuteExW` |
| `win32_gui_resources.h` | `Win32GuiResources`, `snapshot`'s `GuiResources`, called on the ambient worker |
| `strings.h`, `ui_resource_ids.h` | `Text` and `Format` over the string table; the resource ids |

## Threading

`Win32Dispatcher` is the `Dispatcher` of `qinternals.exe`: a message-only window on the UI thread.
`Post`, from any thread, queues a task and posts `WM_APP + 1` unless a wake is pending; a wake runs
queued tasks for at most 30 ms (`kDrainBudget`) and posts another wake for the rest. After `Close`
(shutdown step 1), or once the window is gone, every queued and later task is dropped.

| Path | Use |
|---|---|
| `Post` | A worker's result (services deliveries, the warning watch) |
| `Defer` (`WM_APP + 4`) | UI work a controller call starts, such as opening Show Log or About: it runs from its own message, never inside the controller call, and opens nothing once the window is ending |
| `After` | UI timers: the 1 s launch hold, the 8 s notice, `ModalShells` rechecks |

A `Post` whose wake cannot be posted (the 10,000-message quota) closes the dispatcher with one ERROR
line; a `Defer` in that state runs its task from a timer once the queue is empty, and the first time
is logged at ERROR then.

An exception out of a task, a window message or a `chrome_paint` subclass procedure is logged at
ERROR and the message gets `DefWindowProcW` (`DefSubclassProc`): a throw must not cross user32's
callback. After a throw, a DPI change keeps the old fonts, a dialog whose `OnClosing` threw still
closes, and a dialog whose window is destroyed without `Close` still releases its owner and runs
`OnClosed` (destroying the `Dialog` object first releases the owner only).

### UI task limit

The limit for a UI task is 100 ms. Each dispatcher task, deferred task and timer, and each
`WM_SIZE`, `WM_COMMAND`, `WM_NOTIFY`, `WM_DPICHANGED` and `WM_SETTINGCHANGE` a QInternals window
handles, is one UI task timed by `UiTask` under its name: the `TaskName` the caller passes to
`Post`, `Defer` or `After`, the message name for a window message. Worker results carry their
source ([services README](../services/README.md#task-names)).

Not timed:

- a message that runs a modal loop (a menu, `WM_CONTEXTMENU` with its context menu, a window drag):
  its time is the user's; the command chosen from a context menu is a task (`Copy Name`, `Show
  Handles`);
- the lists' `LVN_GETDISPINFOW`, `NM_CUSTOMDRAW` and `LVN_ODCACHEHINT`, which a list sends inside its
  paint, once per cell or row;
- the list header's drag and width notices, which only defer the `list columns` task.

The process list's `LVN_ITEMCHANGED`, `LVN_COLUMNCLICK` and `LVN_ODFINDITEMW` are tasks under the
notice's name, as is Enter in the Handles tab's Find (`Enter in Find`).

A task's first `ShowWindow` of a top-level window (`Window::ShowTopLevel`) is left out of its time:
it creates the window's DWM redirection bitmap, whose GPU allocation waited up to 492 ms after an
adapter power restore (measured on build 26300). A later show of the same window counts.

QInternals' own code inside that show still counts: each message a QInternals window procedure or
`chrome_paint` subclass procedure handles there is its own UI task (`ShowMessageTask`, named `first
show message`) with the 100 ms limit, and its time counts in the enclosing task. A show nested in
another is left out once, and its handlers' time still counts.

| Task's time | Result |
|---|---|
| Over 100 ms after the left-out time | A stall: logged at WARN, which raises the new-warnings marker, and kept for `stalled()` (the first 32) with its left-out spans (each show's span less the UI tasks inside it) |
| Over 100 ms only with the left-out time | Logged at DEBUG with both times |

`UiSpan(dispatcher, name)` times a step of the innermost running UI task for the stall record:

- A stall's WARN line and `Stall::spans` list each span name over 5 ms, longest first, then
  `other`, the counted time outside every span:
  `UI task <name> took N ms; spans: <a> N ms, <b> N ms, other N ms`.
- A span's time excludes the spans inside it and the time left out inside it. Spans under one name
  add up.
- A task keeps 32 names; a span under another name is counted, and its time stays in `other`.
- Outside every UI task, or directly inside a first show, a span does nothing. It costs two clock
  reads and no allocation.

The Processes delivery (`arrange rows result`, `arrange new pair result`) has a span at each UI
step: in `ProcessesPage::ShowRows` (count text, `LVM_SETITEMCOUNT`, `SyncSelection`,
`EnsureVisible`, `InvalidateRect`, `RequestIcons`), in `ProcessesPage::ShowState` and its
`state_changed_` call, and in `MainWindow::ShowProcessesState` (menus, paused layout, dialogs,
lower pane, status-bar counters and their tooltip, `UpdateCounts`). The controller's own time is
`other`.

Under `-d debug` or finer, `workers::DispatchWatchdog` logs the UI thread's stack during a stall
([workers README](../workers/README.md#tasks)).

## Main window

Menu bar, toolbar, tab strip, five pages and the status row, top to bottom. The menus hold the
implemented commands and the toolbar a fixed set of twelve (`kMenuItems` and `kTools` in
`main_window_parts.h`). Pause Updates follows `ProcessesController` and stays pressed while paused;
`ShellController` keeps each button other than Find Handle or DLL disabled until its command is
implemented.

| Menu | Items |
|---|---|
| File | Restart as Administrator, Exit |
| View | Show Lower Pane, Lower Pane (Handles; Modules and Threads disabled, the reason in their text), Process Tree, Show Pseudo Rows, Columns, Column Sets, Highlight Colors, Heatmap Shading, Show NT Paths, Refresh Now, Pause Updates, Update Interval, Theme |
| Find | Find Handle or DLL: the Handles tab with the focus in Find |
| Help | Show Log, Debug Log File, Open Log Folder, Save Diagnostics, About |

Show NT Paths sets the form of every handle view: `MainWindow` passes it to `HandlesController` and
`ProcessHandlesController`.

Enablement is set from controller state on every change, never in `WM_INITMENUPOPUP`, so an
accelerator sends no disabled command.

| Shortcut | Command |
|---|---|
| Ctrl+1 to Ctrl+5 | Select a tab |
| Ctrl+T | Process Tree |
| Ctrl+L | Show Lower Pane |
| Ctrl+H | Lower Pane: Handles, unless a text field has the focus, where it is the backspace |
| Ctrl+Shift+F | Find Handle or DLL |
| F5 | Refresh Now |
| Space | Pause Updates, unless a text field or a button has the focus (`WM_GETDLGCODE`), which then gets the key |

A held shortcut of the table but Ctrl+1 to Ctrl+5 acts once (`MainWindow::RepeatsShortcut`). Enter
in the Handles tab's Find runs Search (`HandlesPage::PreTranslate`).

Every menu command but a saved column set, and every toolbar button, takes its icon from the
window's `IconCache`, faded while disabled. A check or radio item shows its state as the checked or
unchecked icon, and sets `MFS_CHECKED` for screen readers. The pop-up menus must keep the default
style, which draws the icon in the check column: `MNS_NOCHECK` would draw no icon, and with it no
check state, and `MNS_CHECKORBMP` the system's check mark in place of a checked item's icon.

### Creation order

The open (the dispatched task `open`) makes what the first show draws: the window, its menus, the
toolbar, the tab strip, the Processes page and the status row. Every other view is made later, so
the open stays under the UI task limit, in the theme, fonts and metrics of that moment
(`Theme::ApplyChildren`). Each creation is timed under its own name inside the task that selects or
shows the view, whose time includes it:

| View | Made |
|---|---|
| Lower pane | After the first show (deferred task `lower pane`), or when first shown (`create lower pane`); the Processes page keeps its share empty until then |
| Accessible names | After the lower pane (deferred task `accessible names`); a view made later names its controls in a deferred task of its own |
| Handles page | When its tab is first selected (`create Handles page`) |
| The other tabs' pages | When first selected |

A view not made yet keeps the rows and state its controller shows and renders them when made.

### Toolbar

The buttons are icon only: `TBSTYLE_EX_MIXEDBUTTONS` draws no text on a button without
`BTNS_SHOWTEXT`, but only on a `TBSTYLE_LIST` toolbar; without that style every text draws under its
icon. `BTNS_AUTOSIZE` would size a button to its text. The text stays the button's accessible name.

`ApplyIcons` must run after the buttons and the font are in, since each makes the toolbar measure
its buttons again. It sets their height, for the DPI `WM_DPICHANGED` carries; the width is
comctl32's, icon side + 8 for every mixed button whatever the padding or button size (measured at
100% and 150%).

### Banner and status row

An unelevated run shows `ElevationBanner` under the tab strip; Hide removes it for the run, and
Restart as Administrator is also under File.

The status row holds CPU and Commit, the notice, "Paused", the background-task count and the
new-warnings marker, a button that opens Show Log. CPU and Commit are those of the pair the list
shows, so both freeze while paused. An unknown or failed figure shows its label alone, a failed one
with the reason in the part's tooltip.

## Processes tab

`ProcessesPage` is the first tab's page: the filter row over an `LVS_OWNERDATA` list view, which
shows the arranged rows `ProcessesController` sends. `LVN_GETDISPINFOW` looks a row up by index and
formats one cell (`CellText`), the icon index and the indent (the row's depth, at most 32 icon
widths). Rows of another filter show from the top, or at the selected row when it still shows.
`ShowRows` sends `LVM_SETITEMCOUNT` only for a new row count: the message waited up to 478 ms for
the GPU (measured on build 26300). An unchanged count repaints through `InvalidateRect`.
Typing in the list selects the next row whose name starts with the text (`LVN_ODFINDITEMW`).

| Cell | Text |
|---|---|
| CPU | Percent of all processors with one decimal, `<0.1` below 0.05; blank at 0 and until two snapshots give a rate |
| Memory sizes, byte counts, I/O | Whole K rounded up below 1 M, then M and G with one decimal; I/O is bytes per second, blank at 0 and until known |
| User | `DOMAIN\user`; the SID while the name is looked up or has none |
| Job, Suspended | "yes", or blank; Suspended is "unavailable" for a process whose state is unknown |
| Package, Protection, Services | The package full name; the protection level; the service names between commas; blank for none |
| Started | Local date and time; blank when unknown |
| Kernel Time, User Time | `h:mm:ss.fff` |
| A value whose query failed | The reason: access denied, process exited (only where `OpenProcess` gave `ERROR_INVALID_PARAMETER`), other session (GUI counts), unavailable, or the error code |
| Idle, Interrupts | Their names from the string table; blank where the row has no such value |

### Lower pane

`ProcessesPage` places the `LowerPane` under the list, 40% of the height below the filter row, while
the state's `lower_pane` is on (View > Show Lower Pane, saved). `MainWindow` passes the selection
and the snapshot number (`ProcessesState::snapshot`) to `ProcessHandlesController`, which queries
while the pane shows on the Processes tab and the window is not minimized. The pane's title names the process and the
query's state; its columns are Handle, Type with the type icon, Name, Access and Object (an object
address the system withholds reads "(withheld)"). The pane has no splitter: its share is fixed.

The Process context menu holds Show Handles (`ProcessesController::ShowLowerPane`); a right click
selects the row first. The Handle context menu, in the pane and on the Handles tab, holds Copy Name:
the name or reason as the row shows it. The other items of both menus arrive with their commands and
are not shown before.

### Columns

`ListColumns` applies the state's `ColumnLayout`, changing only the columns that differ, under a
`RedrawPause`: a shown list scrolls and lays out its header after each step. A DPI change pauses the
page the same way. The Process column is always subitem 0, the only one that draws an indent and
icons; the header's display order follows the layout.

A header drag, a width change or a double click on a divider sends the list's columns to the
controller from a deferred task, since the header reports each before it is done. Widths are saved
at 96 DPI, and a column dragged under 20 of those pixels goes back to 20: only the Columns dialog
hides one.

Saving a column set replaces a set of that name. A new set past 20 and a rename to another set's
name leave the dialog open with the reason under the name.

### Highlights and heatmap

A row's category (`snapshot::HighlightCategory`) is its fill, its state icon and its accessible
description, so color is never the only cue. Heatmap Shading replaces the fill per cell, by the
square root of the value's fraction, so a few percent show. Text that would have a contrast under
4.5 on its fill is black or white instead; the gray of a row the filter dims moves only as far as
that contrast needs (`snapshot::DimmedText`).

View > Highlight Colors edits the colors of the theme the window draws, not of both. Its Change
Color posts itself a message before it calls `ColorChooser`: `ChooseColorW` runs its own message
loop, which must not count as one UI task.

### Process icons

`ImageIconCache` owns the list's image list: the generic program icon at index 0, then each
executable's own icon by image path. Only the paths on screen load, on I/O workers in background
mode (`Priority::kLazy`), at most two at a time, so a path that does not answer leaves the other
workers free. The cache holds 512 paths; past that, the one longest off screen gives up its slot. A
DPI change starts an empty list, and a result for the old size is destroyed unused.

The loader is `PrivateExtractIconsW`: it takes the exact size, needs no COM and loads no shell
extension. These keep the generic icon:

- a path of `MAX_PATH` characters or more, the call's limit, and an image without a readable icon,
  which is not read again;
- a program run from a share (a UNC path or a `DRIVE_REMOTE` root). `OnLocalDrive` refuses it before
  any file access: the call does not read the stop token, and a server that does not answer would
  hold the shutdown join past its 5 s bound.

A local path that blocks (a filter driver, a failing disk) still holds its load slot, and the join
with it.

### Accessibility

The list view and the edit keep their own providers. `AccessibleNames` adds, through dynamic
annotation (`IAccPropServices`), their names and each row's UI Automation `FullDescription`, such as
"Tree level 3, service": the level (not in a flat list), the category, and why a value the
highlights read was not. The description is computed when a client reads it;
`ui_native::RowOfAnnotatedChild` decodes the row. MSAA's description is the list's own, the text of
the row's other columns.

The start-up worker loads `oleacc.dll`, which serves the annotations, and a cookie of the
multithreaded apartment keeps COM from freeing it. The page sets the annotations in a task of its
own after the window's first show and must remove them while the controls exist (`WM_DESTROY`).

## Handles tab

`HandlesPage` is the third tab's page, made when the tab is first selected: the Find bar (Find, the
`.*` toggle, Type, Unnamed, Search, Cancel), the snapshot row (Refresh, the snapshot's time,
Auto-refresh, the row count, and the reason a regular expression is refused, as typed), an
`LVS_OWNERDATA` list and the progress row. Its columns are Process with the executable's icon, PID,
Handle, Type with the type icon, and Name.

- Rows: the page shows the controller's vector and keeps no copy; a batch only sets the item count.
  The list shows the rows in the order found until `ShowOrder`, the sort `HandleService::Sort` made
  on a worker, gives each display row its row. Rows appended after a sort follow it in the order
  found.
- Selection and scroll: `HandleListAnchor` keeps the selected and the top row by identity (holder,
  handle value, object) across a sort, an Auto-refresh, a Search or Refresh and the lower pane's
  requery. A new result sets the new count directly, without a pass through no rows. A Search or
  Refresh starts empty: the identities it lacks are restored as its rows arrive, until it ends or
  the user selects a row. Without an object address (the system withholds it from an unelevated
  run), a handle value reused by another object keeps the selection.
- A header click sorts (`HandlesController::SortBy`); a sort in flight shows the busy cursor.
- Process icons: the page looks a row's process up in the snapshot the Processes tab last arranged
  for its image path, and `ImageIconCache` loads the icons on screen. A process missing from that
  snapshot keeps the generic icon.
- Type icons: the page's image list holds the generic icon, then the eleven type icons
  (`ImageIconCache::FixedIndex`), then the executables'. A theme switch replaces the type icons in
  place.
- Names: the drive form, or the NT form under Show NT Paths; a row without a name shows its reason
  in the Name cell, and that reason is its UI Automation description.
- Accessible names: Find, the `.*` toggle, Type, Auto-refresh, the progress bar and the list. The
  pattern's refusal is a polite live region (`AccessibleNames::Live`), announced as it changes.
- Auto-refresh runs only while the tab shows and the window is not minimized.
- The Type and Auto-refresh lists are set only when their value changes, and not while open.

## Theme

`ShellController` resolves Light, Dark or System (Windows' app mode, read on a worker at start and
after `WM_SETTINGCHANGE` "ImmersiveColorSet"). A switch restyles every open window in place: the
main window in the switch's task, then the icons and the open dialogs in two deferred tasks. It
closes an open pop-up menu (`EndMenu`), whose separators would keep the old side.

| Part | Dark | Light |
|---|---|---|
| Title bar | `DWMWA_USE_IMMERSIVE_DARK_MODE` set, then a `SWP_FRAMECHANGED` redraw | Cleared, same redraw |
| Buttons, list boxes, multi-line edits, tooltips | `DarkMode_Explorer`, after `AllowDarkModeForWindow` | `SetWindowTheme` with no name |
| Disabled push buttons' text | Repainted `#808080` after the theme draws it `#cccccc` (`SetDisabledButtonText`, a custom-draw subclass on the button's parent: the top-level window, a page or the banner; for the buttons `MarkPushButton` marked when the theme was applied) | The theme's |
| `WS_EX_CLIENTEDGE` edits (the facts box, Show Log, the process filter) | Outer ring `#555555`, inner the field color, over the theme's near-white border after `WM_NCPAINT` and `WM_PRINT` (`SetEditBorder`) | The theme's client edge (2 px) |
| Single-line edits, combo boxes | `DarkMode_CFD` | `SetWindowTheme` with no name |
| List views | `DarkMode_Explorer` | `SetWindowTheme` with no name |
| List headers | `DarkMode_ItemsView`, the text set in custom draw | `SetWindowTheme` with no name |
| Square between a list's scroll bars | Filled after `WM_NCPAINT` (`SetScrollCorner`): the theme leaves it light | The theme's |
| Tab strip | Painted in place of the control (`SetTabStripColors`) | The control's own drawing |
| Menu bar and the line under it | Painted on `WM_UAHDRAWMENU`, `WM_UAHDRAWMENUITEM`, `WM_NCPAINT`, `WM_NCACTIVATE` (`SetMenuBarColors`) | Subclass removed |
| Pop-up menus | `SetPreferredAppMode` forced dark, then `FlushMenuThemes` | Forced light |
| Toolbar | Background, hot item and the pressed Pause Updates from the palette in custom draw (`TBCDRF_USECDCOLORS`) | The theme's |
| Windows, labels, fields | `WM_CTLCOLOR*` from the palette | System colors |

The ordinals and the menu bar's messages come from `ui_native`; without them the program offers
Light only. The palette's two brushes are replaced at each switch and the icon cache keeps both
inks, so a switch leaves the GDI object count unchanged.

A `WS_BORDER` edit's border is not repainted: it reads `COLOR_WINDOWFRAME` (`#646464`) under Dark.

`DarkMode_Explorer` draws a line 2 px wide at the right edge of each list column, and a list that
was dark leaves those 2 px unfilled under Light too, where no line is drawn (measured on build
26300). `ProcessesPage::FillColumns` therefore fills a highlighted row's columns under Light before
the list draws the cells.

## Icons

The UI icons are SVGs in `assets/icons/ui/`. `scripts/render-icons.sh` (Linux, ImageMagick 6)
renders each in a Light and a Dark ink at 16 to 48 px (100% to 300%) into
`assets/icons/ui/rendered/`; the rendered files are committed, so the build needs no renderer.
`ui_icons.rc.in` embeds them with LICENSE and NOTICE.

The handle type icons are SVGs in `assets/icons/handle/`, one shape per type (File, Directory, Key,
Process, Thread, Event, Mutant, Section, Token, ALPC Port, other). The script renders each in its
type's hue for each theme, from the table in the script, and fails when a hue has under 3:1 contrast
on its theme's list background. `IconCache` keeps them in its inks as `UiIcon::kHandleFile` on, with
their own image list (`HandleImages`) for the lower pane.

`IconCache` holds both inks at one icon size, with the menu bitmaps and image lists made from them.
Once prepared it creates nothing on use, so the UI thread only swaps handles:

- the start-up worker prepares the cache and the window's own icons at the system DPI;
- for another size (a scale changed since sign-in, or `WM_DPICHANGED`), a CPU worker prepares one
  (`MainWindow::RequestIcons`). The window keeps the old cache until the new one arrives and its
  handles are applied; the fonts and layout change at once.

A result older than the latest request, or arriving after the window ended, is destroyed unused. The
window's end cancels every build not finished, and a build that sees the stop destroys its cache on
the worker.

Building on a worker relies on this: icons are USER objects public to every process and bitmaps GDI
objects private to the process, neither bound to a thread (Microsoft Learn "User Objects" and "GDI
Objects"). Microsoft documents no thread rule for image lists; creating and destroying one on
another thread than the one using it is assumed safe.

## Modal dialogs

Every dialog is a `Dialog`. A modal:

- opens only from a user action, owned by `ModalShells::Owner` of the window the user acted in (the
  innermost visible, not minimized modal over it);
- has no minimize box, since a minimized modal leaves its disabled owner unreachable;
- disables its owner while it shows and registers with `ModalShells`; `Close` enables the owner
  before destroying the dialog, also when `OnClosing` throws.

Unsolicited information (a failure, a saved bundle, dark mode unavailable) is a status-bar notice
from the controllers, never a modal. A window opened without a user action must wait in `WhenClear`,
and one about the result of a user action in `WhenReachable`; no window opens either way yet.

### Keyboard focus

The message loop runs `IsDialogMessageW` for the main window and its dialogs, so Tab moves between
controls, Enter is `IDOK` and Escape `IDCANCEL`; in the name box of Organize Column Sets, Enter is
Rename. `Window::OnActivate` gives the focus back to the control that had it, unless it is hidden or
disabled, itself or through a parent; `DefWindowProcW` would give it to the window, where no control
gets the keys. The process list has the focus from the
first activation. A tab change moves the focus off a page it hides and returns it when that tab is
selected again, except by a click on the tab strip, which keeps the focus.

## Busy cursor

`BusyCursor` shows `IDC_APPSTARTING` over the main window and every dialog while the controllers'
summed busy count is above zero or the 1 s launch hold runs, and over a window a modal disabled
while the pointer moves (a click keeps the beep). Background work (the app-mode read) shows in the
status row's count instead.

## Ordered shutdown

Window close, File > Exit (which posts `WM_CLOSE`) and `WM_ENDSESSION` cancel the icon cache builds,
stop the four controllers (every command disabled, no result applied), cancel the icon loads, then
close the dialogs. Close and Exit destroy the window, the message loop ends on `WM_QUIT`, and
`RunProgram` runs `Workers::Shutdown` with the window's trigger. `WM_ENDSESSION` runs
`Workers::Shutdown(kEndSession)` before it returns, since Windows ends the process when it does.
`App` is destroyed after the shutdown: queued tasks use the services it holds.

## Resources

Strings are in `ui_strings.rc`, a fragment `qinternals.rc` includes with the About strings;
`ui_resource_ids.h` holds the ids and is the one kind of header allowed `NOLINT`.

## Testing

`qi_ui_gui_test` (ctest label `gui`, presets `x64-debug-gui` and `x64-release-gui`) needs an
interactive desktop; the default presets leave it out.

`GuiTest` builds an `App` over the real shell services in a temporary portable folder with a fake
launcher, and the real process service over mock processes (`MockSystem`, whose ambient timer a test
starts when it needs one). It runs `ProbeUi` on an I/O worker and opens the window from a dispatched
task, both as `RunProgram` does, and pumps until the controls have their accessible names and the
window holds icons of its DPI's side.

Every `GuiTest` test runs under `ModalStackingCheck`: a `WH_CALLWNDPROCRET` hook on the UI thread
records, inside the show, a top-level window shown while a modal is visible and not owned by an
innermost one, and at the end a visible disabled window with no visible, enabled window it owns.

### Stall check

Every `GuiTest` test fails on a stall, so window creation and every switch task are timed; the
failure names each stalled task with its spans. Each test records its longest UI task's counted time as the XML
property `longest_ui_task_ms`. With `QI_GUI_WATCHDOG=1` the fixture also runs a `DispatchWatchdog`,
and the failure prints the UI thread's stack captured during the stall.

In the gate's traced GUI lane, GPU waits do not count against the limit. With
`QI_GUI_STALLS=<file>`, which that lane sets, a test that plants no stall appends each stall to the
file (`stall_file.h`) instead of failing on it. The gate's `gui-stalls` step
(`scripts/gui_stalls.py`) then subtracts the UI thread's off-CPU time in GPU waits outside the
stall's left-out spans, fails a stall still over 100 ms, and prints each stall's GPU wait time by
form. A wait counts as one when its blocking stack holds the first frame
inside the second, whatever it blocks on:

| Form | Blocking frame | Under | Seen in |
|---|---|---|---|
| allocation fence wait | `VIDMM_GLOBAL::WaitForFences` | `DxgkCddCreateAllocation` | A window open: the DWM redirection bitmap's allocation |
| flush | `VidSchFlushDevice` | `DxgkCddSyncGPUAccess` | A theme switch: comctl32's scroll-bar fade `BitBlt` under `SetWindowTheme`, a GDI copy waiting for queued GPU work |
| GDI sync lock | `DxgkpCddSyncGPUAccess` | `DxgkCddSyncGPUAccess` | A window open: the list's buffered paint, a GDI copy waiting for a lock of the graphics kernel |

A lock wait (`ExpWaitForResource`, `EngAcquireSemaphore*`, `EnterCrit*`, `ExfAcquirePushLock*`)
or a surface wait (`CStagingPool::GetGdiSurface`, or a frame of the forms above) in none of these
forms counts in part by the thread that ended it (`scripts/gui_stalls_chain.py`): the readier of
the `ReadyThread` row readying the UI thread between the wait's start and its switch-in, both
included. The row's stack is the releasing stack. Any other wait counts against the limit. Only the
wait up to the release counts; the time from the release to the switch-in stays in the remainder.
A readier's own wait counts only when it ends at or before the release.

| Form | Subtracted part | Seen in |
|---|---|---|
| chained `<form>` | The overlap of the readier's waits in one of the forms above | A process watch: conhost's GDI copy in `CStagingPool::GetGdiSurface` |
| system graphics | The rest, when the readier is another process's thread releasing from graphics work | A window open: the GDI semaphore under `GreLockVisRgn` in `SetWindowPos`, released by DWM's composition thread |
| GPU completion (DPC) | The wait, when a DPC releases it from the graphics kernel or a display miniport | Not yet in a gate trace |

Graphics work is decided by the innermost releasing frame that is either:

- a graphics frame: any frame in `dxgkrnl`, `dxgmms*`, `cdd`, `dwm.exe`, `dwmcore`, `udwm`,
  `dwmredir`, `dwmghost` or `dwminit` (not `dwmapi`), or a `win32k*` function whose name, or the
  part after a `::`, starts `Gre`, `Eng`, `Dxgk`, `NtGdi`, `Sprite`, `Compositor` or `Redirect`
  (the GDI and DirectX path, so a GDI semaphore release under a USER call is graphics work);
- a USER frame, which decides against: a `win32k*` function matching `NtUser*`, `xxx*`, `zzz*` or
  `RawInputThread`, so a USER lock release from a message queue or input call is not graphics work.

A DPC's row names the interrupted thread. A row with `InDPC` set, or with `KiRetireDpcList`,
`KiExecuteAllDpcs` or `KiInterruptDispatch*` on its stack, is a DPC, classified only by the frames
above the dispatcher frame: a frame in `dxgkrnl`, `dxgmms1`, `dxgmms2`, `cdd` or a display
miniport is a GPU completion. Any other DPC, and one with no dispatcher frame on its stack
(`DPC, stack not separable`), counts against the limit.

The rest of the wait counts against the limit when:

- the wait has no `ReadyThread` row, or several;
- it overlaps a wait of another process's readier, before the release, that is blocked on the
  test process: that overlap counts, and only the rest is classified. The readier's wait is
  blocked when it has no `ReadyThread` row or several, when a thread of the test process readied
  it, or when a thread the chain did not follow readied it and that thread's own waits (any kind)
  are blocked in turn or lie past three readiers in all. A wait a DPC readied is not blocked;
- the readier is a thread of the test process, or releases outside graphics work, and was in no
  lock wait;
- with events dropped (`--dropped` above 0) or `--dropped` absent, for every wait: only the forms
  on the UI thread's own stack count.

A readier that was off CPU in a lock wait has the rest inside its longest such wait classified by
that wait's readier, at most three readiers in all. A readier of the test process on such a hop ends
the chain (a cycle). A failing stall prints its longest wait's readiers and why the wait was not
subtracted. A stall that passes only through these parts keeps its trace and dump.

Each test in that lane first sleeps 30 ms on the UI thread (the clock mark), which places its
steady-clock times in trace time.

### GDI and USER counts

Before the guard and before the reading it asserts, a GDI count test runs `SettleGdi`
(`gdi_settle.h`). It pumps until, for 5 s, the GDI count has not changed, no window of the UI thread
has painted and no `Button` window has received a message other than `WM_TIMER`, at most three
holds. A stable count alone is not enough: uxtheme keeps the DCs and bitmaps of buffered paints and
animations (comctl32's buttons take that path) in a cache that a timer clears some time after their
last use, and a paint can reuse a cached buffer with no count change.

Any message but `WM_TIMER` to a button restarts the hold, since a button also paints directly from a
state change such as `WM_ENABLE`. Not seen: a window of another class drawing outside a paint
message, and a button drawing from `WM_TIMER`. `QI_GUI_SETTLE_HOLD_MS=<ms>` sets the hold for a
diagnostic run, and every settle then prints its text.

A worker that builds an icon cache becomes a GUI thread on its first `user32` call and keeps the
USER objects Windows gives a GUI thread (assumed one per thread, for the thread's life), so the
count tests make the held CPU workers GUI threads before their guard and record the USER count's
change as the XML property `gui_thread_user_objects`. Each settle's count change, and the
`ProcessesPaintTest` count failure from the guard to the reading, also give the change in the
process's GUI threads (`GuiThreads`) and each GUI thread that ended: id, name and the module of its
start address.

`ProcessesPaintTest`'s switch test discounts a USER change of -N when GDI is back at its baseline
and exactly N GUI threads ended, none named `qi-` and each starting in a module other than the test
executable (`EndedThreadsAccountFor`); any other change fails. Observed in a Release run: USER -1
beside GUI threads 7 -> 6. Assumed: the thread was one the system created and ended on an idle
timeout.

Under `QI_GUI_STALLS` a GDI count test also writes a delta other than 0 to the file
(`RecordGdiReading`), and `gui-stalls` lists from the trace (`scripts/qi-gdi.wprp`) each object
whose ownership by the test process changed between the guard and the reading.

### Pixel checks

Pixel checks read `CapturedWindow`: the pending paints run, then `BitBlt` copies the window DC, so
the check reads what `WM_NCPAINT` and `WM_PAINT` drew. Do not use `PrintWindow` with
`PW_RENDERFULLCONTENT`: it returned a black bitmap in the test process (measured on build 26300).
That the copy reads the window's DWM redirection surface, whatever covers the window on the screen,
is assumed, not measured.

### Tests

| Test | Guards |
|---|---|
| `Win32DispatcherTest` | Task order, the drain budget and `Close`; what counts as a stall, with planted 150 ms tasks (a posted task's name and its spans, longest first with `other`, in its stall record and WARN line; a span outside a task or directly inside a first show records nothing) and slow, nested and repeated first shows; a `Defer` on a full message queue, an `After` without a timer and a throwing window message |
| `DialogTest` | A throw from `OnClosing` or `OnCreate` leaves no disabled owner, no registered modal and no GDI or USER object |
| `ModalShellsTest` | The owner and the waits; `ModalStackingCheck` reports planted violations |
| `ProgramTest` | A start-up that throws ends `RunProgram` with 1 and the reason on stderr; `SeDebugPrivilege` is enabled before it |
| `MainWindowTest` | The window, its dialogs, the busy cursor, the icon cache swap and the three ways to end; a stall in `WM_CREATE` is counted (planted); GDI and USER counts. Not covered, both destroying an icon cache on the worker: a result the closed dispatcher drops, and a build stopped at `Quit` after it constructed its cache |
| `MainWindowMenuTest` | Every menu command has an icon, in pop-ups of the default style, which draws it and a check item's state |
| `MainWindowLayoutTest` | A DPI change invalidates the strip the page uncovers |
| `ToolbarTest` | Icon-only buttons of one size in both themes and at 1.5 times the DPI (a synthetic `WM_DPICHANGED`); the tips |
| `ElevationBannerTest` | The banner by elevation; one whose buttons cannot be made takes no place |
| `WindowFocusTest` | The focus across activation, tabs and a disabled page |
| `ProcessesTabTest` | Rows and cell texts, sort, filter, pause, selection, shortcuts and a hidden tab |
| `HandlesTabTest` | Over the real handle service: a search finding this process's file by name; Cancel; a refused pattern's reason as typed; a theme switch with rows shown; GDI and USER counts over 50 tab switches with rows shown; two searches with Unnamed and an Auto-refresh over the whole system with no UI task over 100 ms; Find Handle or DLL; the lower pane following the selection and hidden by Show Lower Pane; the three context menus held open 150 ms, with Copy Name and Show Handles chosen, the menu key's menu, and GDI and USER counts; the selection kept across two sorts, a Refresh and an Auto-refresh; no lower-pane query while minimized; both handle views made after the first show (a hook refuses them while the window is hidden), in a theme set before |
| `ProcessesPaintTest` | Every scroll step and update of 2,000 rows paints within 100 ms; an update sends `LVM_SETITEMCOUNT` only for a new row count; GDI and USER counts over 50 theme switches |
| `ProcessesChoicesTest` | Highlight colors, heatmap, columns and their sets, the update interval, CPU and Commit |
| `HighlightDialogTest` | A sample keeps its color in a selected or hot row; the focus on the list |
| `ListThemeTest` | No unfilled column edge under Light after Dark; the column lines under Dark |
| `ListColumnsTest`, `RedrawPauseTest` | A layout change sends only the messages it needs and paints once |
| `ImageIconCacheTest`, `LoadImageIconTest` | The load limit, the bound, a DPI change or destruction during a load; shares and mapped drives refused |
| `RowColorsTest`, `CellTextTest` | Dimmed text's contrast on every fill; a failed query's reason, with `ERROR_INVALID_PARAMETER` read as an exited process only where the open gave it |
| `GuiResourcesTest` | The counts equal `GetGuiResources`; another session's process is refused before the call |
| `ThemeTest` | The main window, About and Show Log follow a switch, also the owner a modal disabled; the app-mode read; GDI and USER counts and the icon cache over 50 switches |
| `UiaNamesTest` | The names and row descriptions a UI Automation client reads, also past the sixteenth row, the Handles tab's controls and a nameless row's reason; a planted unnamed button reads empty |
| `UiStringsTest` | Every `IDS_` id loads and is not empty |
| `IconSwapsTest` | Disabled, run by name: prints the GDI and USER counts after each of ten icon swaps |
