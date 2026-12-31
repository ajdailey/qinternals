# UI task limit

The 100 ms limit of a UI task in [`ui`](../README.md): what is timed, and what a stall records.

The limit for a UI task is 100 ms. Each dispatcher task, deferred task and timer, and each
`WM_SIZE`, `WM_COMMAND`, `WM_NOTIFY`, `WM_DPICHANGED` and `WM_SETTINGCHANGE` a QInternals window
handles, is one UI task timed by `UiTask` under its name: the `TaskName` the caller passes to
`Post`, `Defer` or `After`, the message name for a window message. Worker results carry their
source ([services README](../../services/README.md#task-names)).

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
([workers README](../../workers/README.md#tasks)).
