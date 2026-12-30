# ui

The Win32 views of `qinternals.exe` (layer 9): the main window, the Processes tab with its lower
pane, the Handles, Modules and Network tabs, the dialogs, the theme, the UI icons, the Win32 dispatcher,
`ModalShells` and the busy cursor. The views render controller state and forward input to the
controllers (`ShellController`, `ProcessesController`, `HandlesController`,
`ProcessHandlesController`, `ModulesController`, `ProcessModulesController`, `NetworkController`,
`SignaturesController`, `LogController`, `AboutController`, `SymbolsController`); they hold no domain state, and the controllers decide every enabled state, a
context menu item's per row included (`controllers::CommandsOf`). A ui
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
| `lower_pane.h`, `handles_pane.h`, `modules_pane.h` | `LowerPane`, the frame of the Processes tab's lower pane; its views `HandlesPane` and `ModulesPane` |
| `network_page.h`, `network_cells.h` | `NetworkPage`, the Network tab; its columns, each cell's text, the mark colors and the copies ([Network tab](#network-tab)) |
| `search_page.h`, `handles_page.h`, `modules_page.h` | `SearchPage`, the frame of the Handles and Modules tabs' pages `HandlesPage` and `ModulesPage` |
| `report_list.h`, `handle_cells.h`, `module_cells.h` | What those lists share: columns, sort arrow, `ListAnchor`, context menus; each kind's columns, cell texts and context menu |
| `list_columns.h`, `row_colors.h`, `redraw_pause.h` | The columns of a list with a chooser (`ListColumnsOf`: the Processes and Network tabs) and the colors; `RedrawPause` draws a change of several steps once |
| `window_moves.h` | `WindowMoves`: new places for several children in one step |
| `processes_dialogs.h`, `column_dialogs.h`, `highlight_dialog.h`, `check_list.h`, `color_chooser.h` | The Processes tab's dialogs and the Network tab's Columns; `ColorChooser`, a seam over `ChooseColorW` |
| `elevation_banner.h` | `ElevationBanner`: what an unelevated run lacks |
| `image_icons.h` | `ImageIconCache`: the programs' own icons |
| `accessible_names.h` | `AccessibleNames`: names and row descriptions for screen readers |
| `text_window.h`, `about_dialog.h` | Show Log and Licenses; About |
| `symbols_dialog.h` | `SymbolsDialog`, Options > Symbols; `SymbolsWindow`, its view, which the main window holds ([Options > Symbols](#options--symbols)) |
| `theme.h`, `chrome_paint.h` | `Palette`, `Theme`; what the dark theme paints itself |
| `icons.h`, `metrics.h` | `IconCache` and the window icons; fonts and spacing per DPI |
| `modal_shells.h`, `busy_cursor.h` | `ModalShells`, `BusyCursor` |
| `win32_launcher.h` | `Win32Launcher`, the services' `Launcher` through `ShellExecuteExW` and `SHOpenFolderAndSelectItems` |
| `explorer_launcher.h` | `ExplorerLauncher`, the same for an elevated run; `MakeLauncher`, the choice ([Launchers](#launchers)) |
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
  Modules`);
- the lists' `LVN_GETDISPINFOW`, `NM_CUSTOMDRAW` and `LVN_ODCACHEHINT`, which a list sends inside its
  paint, once per cell or row;
- the list header's drag and width notices, which only defer the `list columns` task.

The process list's `LVN_ITEMCHANGED`, `LVN_COLUMNCLICK` and `LVN_ODFINDITEMW` are tasks under the
notice's name, as is Enter in a search page's Find (`Enter in Find`).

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
| View | Show Lower Pane, Lower Pane (Handles, Modules; Threads disabled, the reason in its text), Process Tree, Show Pseudo Rows, Columns, Column Sets, Highlight Colors, Heatmap Shading, Show NT Paths, Refresh Now, Pause Updates, Update Interval, Theme. Columns and Refresh Now act on the Network tab's list while it is selected, on the Processes tab's otherwise; Column Sets act on the Processes tab's and are disabled while the Network tab is selected |
| Find | Find Handle or DLL: the Handles tab with the focus in Find |
| Options | Verify Signatures, off at first; Check Revocation Online, on at first, whose text names the servers and the download it stops; Resolve Addresses, on at first; Symbols ([Options > Symbols](#options--symbols)) |
| Help | Show Log, Debug Log File, Open Log Folder, Save Diagnostics, About |

Show NT Paths sets the form of every handle and module view: `MainWindow` passes it to their four
controllers.

Enablement is set from controller state on every change, never in `WM_INITMENUPOPUP`, so an
accelerator sends no disabled command.

| Shortcut | Command |
|---|---|
| Ctrl+1 to Ctrl+5 | Select a tab |
| Ctrl+T | Process Tree |
| Ctrl+L | Show Lower Pane |
| Ctrl+H | Lower Pane: Handles, unless a text field has the focus, where it is the backspace |
| Ctrl+D | Lower Pane: Modules |
| Ctrl+Shift+F | Find Handle or DLL |
| F5 | Refresh Now |
| Space | Pause Updates, unless a text field or a button has the focus (`WM_GETDLGCODE`), which then gets the key |

A held shortcut of the table but Ctrl+1 to Ctrl+5 acts once (`MainWindow::RepeatsShortcut`). Enter
in the Find of the Handles or Modules tab runs Search (`SearchPage::PreTranslate`).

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
| Lower pane | After the first show (deferred task `lower pane`), or when first shown (`create lower pane`); the Processes page keeps its share empty until then. Each view is made when it is first the one shown |
| Accessible names | After the lower pane (deferred task `accessible names`); a view made later names its controls in a deferred task of its own |
| Handles, Modules and Network pages | When their tab is first selected (`create Handles page`, `create Modules page`, `create Network page`): hidden, in the window's font, and placed last (`PlacePage`), which lays them out once |
| The Activity tab's page | An empty page, when first selected |

A view not made yet keeps the rows and state its controller shows and renders them when made.

Find Handle or DLL and the Handles tab's Modules button set the focus in Find from a deferred task,
`focus Find` (`MainWindow::DeferFocusFind`), since `SetFocus` also activates a window that is not
active. Selecting another tab, the end of the window or a modal over it drops the task. Windows
delivers posted messages before input, so a key pressed after the command goes to Find; only where
`Defer` falls back to its timer does a key come first, and it goes to the control that has the
focus, if any.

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

The status row holds CPU and Commit, the notice, the Network tab's part while that tab is selected,
"Paused", the task button and the new-warnings marker, a button that opens Show Log. The task button shows while a task runs (`controllers::RunningTasks`) and
counts them; hidden, it leaves its room to the notice. Pressed, it opens a menu with each task and its
figures; choosing one stops it, unless that task ended while the menu was open. The menu's loop is not
a UI task, so `WM_COMMAND` handles the button before it starts one. CPU and Commit are those of the pair the list
shows, so both freeze while paused. An unknown or failed figure shows its label alone, a failed one
with the reason in the part's tooltip. The notice has its whole text as its tooltip and is a live
region, which a screen reader reads as it changes: the result of Verify Signature can show nowhere else.

### Text of other programs

A name, path or description can hold characters that do not show or that turn the text around them.
The views mark those (U+FFFD, `common` `visible_text.h`) where they give the text to Windows:

| Text | Marked by |
|---|---|
| A cell of a list | `SetItemText`, in the list's own buffer, so a row that is painted costs no copy |
| A string with fields: notices, tooltips, captions, questions | `Format`, for its text arguments |
| Row descriptions, filter choices, menu items, About | `VisibleText` at the call |

Copy commands put the exact text on the clipboard.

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
| Memory % | Private working set of the physical memory available to Windows, one decimal as CPU |
| Network | Send plus receive rate in Mbps, one decimal as CPU, from the counters session while the column shows; "(administrator)" unelevated, "(unavailable)" when the session failed, blank until the rows carry the session's first rate, and for Idle and Interrupts |
| Disk | Read plus write rate in MB/s of 2^20 bytes, one decimal as CPU, from the disk counters session while the column shows; the other texts as Network |
| Memory sizes, byte counts, I/O | Whole K rounded up below 1 M, then M and G with one decimal; I/O is bytes per second, blank at 0 and until known |
| User | `DOMAIN\user`; the SID while the name is looked up or has none |
| Job, Suspended | "yes", or blank; Suspended is "unavailable" for a process whose state is unknown |
| Description, Company, Version | The text of the file's version resource; blank until it was read, and for a file without one |
| Verified Signer | `services::SignerText`: the verdict, then the signer, or the verdict alone where it trusts no signer. Blank for a file not checked; the row's description says why: the option off, the check running or stopped, or the image path not read |
| Package, Protection, Services | The package full name; the protection level; the service names between commas; blank for none |
| Started | Local date and time; blank when unknown |
| Kernel Time, User Time | `h:mm:ss.fff` |
| A value whose query failed | The reason: access denied, process exited (only where `OpenProcess` gave `ERROR_INVALID_PARAMETER`), other session (GUI counts), unavailable, or the error code |
| Idle, Interrupts | Their names from the string table; blank where the row has no such value |

### Lower pane

`ProcessesPage` places the lower pane under the list, 40% of the height below the filter row, while
the state's `lower_pane` is on (View > Show Lower Pane, saved). `lower_view`, also saved, names the
view it shows, `HandlesPane` or `ModulesPane`: two windows of one frame (`LowerPane`), of which
`MainWindow::PlaceLowerPane` gives the page one. `MainWindow` passes the selection and the snapshot
number (`ProcessesState::snapshot`) to both views' controllers; only the one shown queries
([controllers README](../controllers/README.md#selectionquery)). The pane's title names the process
and the query's state. The pane has no splitter: its share is fixed.

| View | Columns |
|---|---|
| Handles | Handle, Type with the type icon, Name, Access, Object (an address the system withholds reads "(withheld)") |
| Modules | The Modules tab's but Process and PID; Verified, the last, only while Verify Signatures is on. Adding or removing it keeps the other widths; a new DPI sets every one |

The rows of all three lists have a context menu:

| Context menu | Items |
|---|---|
| Process | Show Handles, Show Modules (`ProcessesController::ShowLowerPane`); Verify Signature for a process with a file |
| Handle, in the pane and on the Handles tab | Copy Name: the name or reason as the row shows it |
| Module, in the pane and on the Modules tab | Copy Path: the path as the row shows it, without the mapped file after it, disabled for a process whose modules could not be read; Open File Location, disabled for a row without a drive or UNC path; Verify Signature for a row with a file |

A right click selects the row first. The menus' other items arrive with their commands and are not
shown before. Open File Location runs on a thread of its own ([services
README](../services/README.md#launcher-calls)).

### Launchers

`MakeLauncher` picks the services' `Launcher` once, at the start:

| Run | Launcher | Open | Show in folder |
|---|---|---|---|
| Not elevated | `Win32Launcher` | `ShellExecuteExW` | `SHOpenFolderAndSelectItems` on an item ID list |
| Elevated, or its elevation is unknown | `ExplorerLauncher` | The `ShellExecute` method of the desktop's Explorer | The same method: `explorer.exe /select,"<path>"` |

The program that opens a folder or a URL is the user's choice in the registry, which any program of the
user can change. Never start it from an elevated run: it would be elevated too. `ExplorerLauncher`
reaches the running Explorer through `IShellWindows` and fails, with the notice of the command, when
none is there. One that does not answer holds the calling thread ([services
README](../services/README.md#launcher-calls)). It does not fall back to a start of its own.

- Explorer reports no failure to open, so a missing program shows Explorer's own message.
- A path that holds a quotation mark is refused; in quotation marks a comma stays part of the path.
- With User Account Control off, Explorer is elevated itself, and so is what it opens.
- Restart as Administrator starts QInternals' own program and uses `ShellExecuteExW` in both.

### Columns

`ListColumns` (`ListColumnsOf` over `ColumnLayout`; the Network tab's is `NetworkListColumns`) applies the state's layout, changing only the columns that differ, under a
`RedrawPause`: a shown list scrolls and lays out its header after each step. A DPI change pauses the
page the same way, and the search tabs' drop-down lists pause while they are filled. The Process
column is always subitem 0, the only one that draws an indent and icons; the header's display order
follows the layout.

The CPU, Memory %, Disk and Network headers carry the totals of the pair the list shows
(`HeaderTotalText`, `ShowHeaderTotals`), so they freeze while paused: "CPU 12%", "Memory 41%"
(physical memory in use), "Disk 7%" (the disks' mean active time) and "Network 3.2 Mbps" (the
hardware adapters, 10^6 bit/s). A total that is unknown or failed shows the title alone, and a
hidden column none. An item is set only when its text differs, so an unchanged header does not
repaint. The Columns dialog and the settings keep the plain titles. The default widths
(`column_layout.cpp`, in 96-DPI units) are constants with margin for the widest totals at 100% to
200% scale, since `snapshot` builds the default layout without a font to measure.

A header drag, a width change or a double click on a divider sends the list's columns to the
controller from a deferred task, since the header reports each before it is done. Widths are saved
at 96 DPI, and a column dragged under 20 of those pixels goes back to 20: only the Columns dialog
hides one.

Saving a column set replaces a set of that name. A new set past 20 and a rename to another set's
name leave the dialog open with the reason under the name.

### File columns

The cells look up what `ProcessesState::files` holds while the list paints; an answer repaints the list
and moves no row. The page names the rows on screen with the icons it asks for, and the controller reads
only their files ([FileFactsTracker](../controllers/README.md#filefactstracker)); the lower pane reports
its rows on screen the same way (`LowerPane::ReportOnScreen`). Turning Verify Signatures on shows
Verified Signer. Verify Signature gives its result as a status-bar notice with the verdict and the
signer, and in the column when that shows.

### Highlights and heatmap

A row's category (`snapshot::HighlightCategory`) is its fill, its state icon and its accessible
description, so color is never the only cue. Heatmap Shading replaces the fill per cell, by the
square root of the value's fraction, so a few percent show. Text that would have a contrast under
4.5 on its fill is black or white instead; the gray of a row the filter dims moves only as far as
that contrast needs (`snapshot::DimmedText`).

The .NET category comes from a background check of the rows on screen
([controllers README](../controllers/README.md#dotnettracker)), which the page names with the icons
it asks for: a row takes its color once its check is done. The check's accuracy is not measured
([snapshot README](../snapshot/README.md#net-check)).

The packed category comes from the headers of the file, read as the file columns are. Its word is "may be
packed", and the row's description names the rule and the section: the signs prove nothing
([pe README](../pe/README.md#packed-images)).

View > Highlight Colors edits the colors of the theme the window draws, not of both. Its Change
Color posts itself a message before it calls `ColorChooser`: `ChooseColorW` runs its own message
loop, which must not count as one UI task.

### Process icons

`ImageIconCache` owns the list's image list: the generic program icon at index 0, then each
executable's own icon by image path. Only the paths on screen load, on I/O workers in background
mode (`Priority::kLazy`), at most two at a time, so a path that does not answer leaves the other
workers free. The cache holds 512 paths; past that, the one longest off screen gives up its slot. A
DPI change starts an empty list, and a result for the old size is destroyed unused. A program whose
path has `MAX_PATH` characters or more keeps the generic icon: `PrivateExtractIconsW` finds none
there, with the `\\?\` prefix or without (measured on 26300, the system's long paths off).

The loader is `PrivateExtractIconsW`: it takes the exact size, needs no COM and loads no shell
extension. These keep the generic icon:

- an image without a readable icon, which is not read again;
- a program run from a share (a UNC path or a `DRIVE_REMOTE` root). `native::OnLocalDrive` refuses it
  before any file access: the call does not read the stop token, and a server that does not answer would
  hold the shutdown join past its 5 s bound.

The call cannot be ended. A local path that blocks (a filter driver, a failing disk) or an image that
takes Windows long still holds its load slot, and the join with it.

### Accessibility

The list view and the edit keep their own providers. `AccessibleNames` adds, through dynamic
annotation (`IAccPropServices`), their names and each row's UI Automation `FullDescription`, such as
"Tree level 3, service": the level (not in a flat list), the category, and why a value the
highlights read was not, the .NET check included. The description is computed when a client reads it;
`ui_native::RowOfAnnotatedChild` decodes the row. MSAA's description is the list's own, the text of
the row's other columns.

The start-up worker loads `oleacc.dll`, which serves the annotations, and a cookie of the
multithreaded apartment keeps COM from freeing it. The page sets the annotations in a task of its
own after the window's first show and must remove them while the controls exist (`WM_DESTROY`).

## Handles and Modules tabs

`HandlesPage` and `ModulesPage` are the third and fourth tabs' pages, made when their tab is first
selected. Both are a `SearchPage`: the Find bar (Find, the `.*` toggle, the page's filters, Search,
Cancel), the snapshot row (Refresh, the snapshot's time, Auto-refresh, the row count, and the reason
a regular expression is refused, as typed), an `LVS_OWNERDATA` list and the progress row.

The Find bar and the snapshot row wrap (`LayoutRows`): a control that does not fit starts another
row, a static text with the control after it. Find, at least 5 text heights wide, and the reason a
pattern is refused, at least 12, take what the others on their row leave. At the window's least size
(480 by 480 px at 96 DPI) every control is whole, and the list has its header and at least three
rows under the elevation banner. `WindowMoves` places the controls in one step (`DeferWindowPos`).

| | Handles | Modules |
|---|---|---|
| Filters | Type, Unnamed | Mapped views (on), Relocated only, Verify, Not verified only (enabled with Verify) |
| Columns | Process, PID, Handle, Type with the type icon, Name | Process, PID, Base, Size, Kind, Path, Verified, Architecture, Relocation, Load Count, Load Reason |
| Rows arrive | In batches, with a percentage and a progress bar | Once, sorted, when the search completes; the rows before stay until then. With Verify, the progress row counts the files checked, with a bar |
| A row without its data | The reason in the Name cell | The loader reason in Load Count and Load Reason, worded as `qi modules -v`; a process whose modules could not be read has one row with the reason in Path |

- Rows: a page shows the controller's vector and keeps no copy. The list shows the rows in the order
  found until an order, a sort made on a worker, gives each display row its row: with the rows, in
  one step, or alone (`ShowOrder`) for a header click. Handle rows
  appended after a sort follow it in the order found.
- Selection and scroll: `ListAnchor` keeps the selected and the top row by identity (`ListRowKey`: the
  process, then the handle value and object, or the module's base and size) across a sort, an
  Auto-refresh, a Search or Refresh and the lower pane's requery. A new result sets its count
  and order at once, with one `ListAnchor`: a pass through no rows, or through the result's own
  order, would lose the top row. A handle search starts empty: the identities it lacks are
  restored as its rows arrive, until it ends or the user selects a row. Without an object address
  (the system withholds it from an unelevated run), a handle value reused by another object keeps the
  selection.
- A header click sorts (`SortBy`); a sort in flight shows the busy cursor.
- Process icons: the page looks a row's process up in the snapshot the Processes tab last arranged
  for its image path, and `ImageIconCache` loads the icons on screen. A process missing from that
  snapshot keeps the generic icon.
- Type icons: the Handles page's image list holds the generic icon, then the eleven type icons
  (`ImageIconCache::FixedIndex`), then the executables'. A theme switch replaces the type icons in
  place.
- Names and paths: the drive form, or the NT form under Show NT Paths. A 32-bit image of a 32-bit
  process shows the file that is mapped, not the loader's `System32` form.
- A module whose path names another file than the mapped one has the mapped file after it in the Path
  cell ([services README](../services/README.md#mapped-file)), and in the row's description, since the
  cell can be cut.
- Verified is blank for a file that was not checked, with the reason in the row's description, and
  "(no file)" for a row without one. Not verified only is named for what it leaves in: unsigned,
  untrusted and unknown alike.
- Load Count reads "pinned" for a module the loader never unloads (0xFFFFFFFF) and sorts by the
  number.
- Processes not read: their rows show while neither a pattern nor Relocated only filters the list,
  since they have no path to match; the progress row counts them after every search. System's reason
  in a run without administrator rights is that the driver list needs them.
- System's mapped files: after a search that lists mapped views, the progress row also states why
  some are missing, or how many have no name (`ModulesState::system_views`).
- Modules, on the Handles tab's Find bar, takes Find's pattern and the `.*` toggle to the Modules tab
  and searches there, so Find Handle or DLL reaches both.
- Accessible names: Find, the `.*` toggle, Type, the Modules button, Auto-refresh, the progress bar
  and the list; a check box is named by its text. A row's reason is its UI Automation description.
  The pattern's refusal is a polite live region (`AccessibleNames::Live`), announced as it changes.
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

## Options > Symbols

`SymbolsDialog`, modal, holds the server's URL with Microsoft's Server, which fills in
`https://msdl.microsoft.com/download/symbols`, and the cache folder with Browse (the shell's folder
chooser, owned by the dialog, opened at the cache field's folder) and Open; then Test, Stop, Clear
Cache, OK and Cancel. A refused choice, and each result, shows in the line under the note, a live
region a screen reader reads when it changes; a field change clears it, and OK with a refused
choice keeps the dialog open. The fields and the result line have accessible names. Test, Clear
Cache and Open run on workers; the dialog stays usable, and the busy cursor shows while they run.
Browse runs the shell's chooser on the UI thread, from a message of its own outside the timed
`WM_COMMAND` task, as a context menu runs: its message loop is the user's time. Closing the dialog
cancels a Test. The window's end stops the controller and destroys the dialog.

## Busy cursor

`BusyCursor` shows `IDC_APPSTARTING` over the main window and every dialog while the controllers'
summed busy count is above zero or the 1 s launch hold runs, and over a window a modal disabled
while the pointer moves (a click keeps the beep). Background work (the app-mode read) shows in the
status row's count instead.

## Ordered shutdown

Window close, File > Exit (which posts `WM_CLOSE`) and `WM_ENDSESSION` cancel the icon cache builds,
stop the controllers (every command disabled, no result applied), cancel the icon loads, then
close the dialogs. Close and Exit destroy the window, the message loop ends on `WM_QUIT`, and
`RunProgram` runs `Workers::Shutdown` with the window's trigger. `WM_ENDSESSION` runs
`Workers::Shutdown(kEndSession)` before it returns, since Windows can end the process when it does.
Its join takes at most 3 s of the 5 s Windows gives the message
([workers](../workers/README.md#join-expiry)); the window's own part waits for nothing.
`WM_QUERYENDSESSION` returns TRUE at once.
`App` is destroyed after the shutdown: queued tasks use the services it holds.

## Resources

Strings are in `ui_strings.rc`, a fragment `qinternals.rc` includes with the About strings;
`ui_resource_ids.h` holds the ids and is the one kind of header allowed `NOLINT`.

## Network tab

`NetworkPage` is the fifth tab's page, made when its tab is first selected, over
`NetworkController`: the filter row (the edit, Clear, the TCP, UDP and Listening boxes, the row
count) over an `LVS_OWNERDATA` list. It shows while the tab is selected and the window is not
minimized (`ShowBoundViews`); hidden, nothing reads the tables and the list does not count. The
network counters session runs while it or the Processes tab's Network column counts.
Pause Updates and Update Interval are the Processes tab's, forwarded to the network list, so one
"Paused" holds both. A new, changed or closed row is filled with the palette's mark (`added`,
`changed`, `closed`) until the next rows show; its description names the mark, so color is never
the only sign. Columns, cells, the status part and the context menu are in
[Network tab](docs/network-tab.md).

## Testing

`qi_ui_gui_test` (ctest label `gui`, presets `x64-debug-gui` and `x64-release-gui`) needs an
interactive desktop; the default presets leave it out. `qi_ui_test` (default lane) opens no window.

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

### Stall check

Every `GuiTest` test fails on a UI task over 100 ms, so window creation and every switch task are
timed. In the gate's traced GUI lane the `gui-stalls` step decides instead, leaving out the time the
UI thread waited for the GPU: [Stall check](docs/stall-check.md).

### GDI and USER counts

A count test pumps until the window is at rest (`SettleGdi`), does its switches, settles again and
asserts that neither count moved: [GDI and USER counts](docs/gdi-user-counts.md).

### Pixel checks

Pixel checks read `CapturedWindow`: the pending paints run, then `BitBlt` copies the window DC, so
the check reads what `WM_NCPAINT` and `WM_PAINT` drew. Do not use `PrintWindow` with
`PW_RENDERFULLCONTENT`: it returned a black bitmap in the test process (measured on build 26300).
That the copy reads the window's DWM redirection surface, whatever covers the window on the screen,
is assumed, not measured.

### Tests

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
