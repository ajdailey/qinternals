# Main window

`MainWindow` of [`ui`](../README.md): menus, shortcuts, creation order, toolbar and status row.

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
| Options | Verify Signatures, off at first; Check Revocation Online, on at first, whose text names the servers and the download it stops; Resolve Addresses, on at first; Symbols ([Options > Symbols](../README.md#options--symbols)) |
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

## Creation order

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

## Toolbar

The buttons are icon only: `TBSTYLE_EX_MIXEDBUTTONS` draws no text on a button without
`BTNS_SHOWTEXT`, but only on a `TBSTYLE_LIST` toolbar; without that style every text draws under its
icon. `BTNS_AUTOSIZE` would size a button to its text. The text stays the button's accessible name.

`ApplyIcons` must run after the buttons and the font are in, since each makes the toolbar measure
its buttons again. It sets their height, for the DPI `WM_DPICHANGED` carries; the width is
comctl32's, icon side + 8 for every mixed button whatever the padding or button size (measured at
100% and 150%).

## Banner and status row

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
