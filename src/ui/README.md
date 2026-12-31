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
| `network_page.h`, `network_cells.h` | `NetworkPage`, the Network tab; its columns, each cell's text, the mark colors and the copies ([Network tab](docs/network-tab.md)) |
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

## Topics

| Document | Contents |
|---|---|
| [Main window](docs/main-window.md) | Menus, shortcuts, creation order, toolbar, elevation banner and status row |
| [Processes tab](docs/processes-tab.md) | Cells, lower pane, context menus, columns, highlights, program icons and accessibility |
| [Handles and Modules tabs](docs/handles-and-modules-tabs.md) | The search page both share, their filters, columns and selection |
| [Network tab](docs/network-tab.md) | Columns, marks, status part and commands |
| [Theme and icons](docs/theme-and-icons.md) | What a Light and Dark switch changes per control; the rendered icons and `IconCache` |
| [UI task limit](docs/ui-task-limit.md) | What counts as a UI task, stalls and `UiSpan` |
| [Testing](docs/testing.md) | `GuiTest`, the pixel checks and what each test guards; the [stall check](docs/stall-check.md) and the [GDI and USER counts](docs/gdi-user-counts.md) |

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

A UI task must end within 100 ms. Name each task passed to `Post`, `Defer` or `After`: a stall is
logged under that name ([UI task limit](docs/ui-task-limit.md)).

## Text of other programs

A name, path or description can hold characters that do not show or that turn the text around them.
The views mark those (U+FFFD, `common` `visible_text.h`) where they give the text to Windows:

| Text | Marked by |
|---|---|
| A cell of a list | `SetItemText`, in the list's own buffer, so a row that is painted costs no copy |
| A string with fields: notices, tooltips, captions, questions | `Format`, for its text arguments |
| Row descriptions, filter choices, menu items, About | `VisibleText` at the call |

Copy commands put the exact text on the clipboard.

## Launchers

`MakeLauncher` picks the services' `Launcher` once, at the start:

| Run | Launcher | Open | Show in folder |
|---|---|---|---|
| Not elevated | `Win32Launcher` | `ShellExecuteExW` | `SHOpenFolderAndSelectItems` on an item ID list |
| Elevated, or its elevation is unknown | `ExplorerLauncher` | The `ShellExecute` method of the desktop's Explorer | The same method: `explorer.exe /select,"<path>"` |

The program that opens a folder or a URL is the user's choice in the registry, which any program of the
user can change. Never start it from an elevated run: it would be elevated too. `ExplorerLauncher`
reaches the running Explorer through `IShellWindows` and fails, with the notice of the command, when
none is there. One that does not answer holds the calling thread
([services](../services/docs/shell-services.md#launcher-calls)). It does not fall back to a start of
its own.

- Explorer reports no failure to open, so a missing program shows Explorer's own message.
- A path that holds a quotation mark is refused; in quotation marks a comma stays part of the path.
- With User Account Control off, Explorer is elevated itself, and so is what it opens.
- Restart as Administrator starts QInternals' own program and uses `ShellExecuteExW` in both.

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

## Testing

`qi_ui_gui_test` (ctest label `gui`, presets `x64-debug-gui` and `x64-release-gui`) needs an
interactive desktop; the default presets leave it out. `qi_ui_test` (default lane) opens no window. The fixture and
what each test guards are in [Testing](docs/testing.md).
