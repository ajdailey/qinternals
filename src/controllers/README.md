# controllers

One controller per tab and window: it holds the model state its view renders, computes every
command's enablement and the busy count, and starts work through `services`. A controller runs on
the controller thread (the UI thread in `qinternals.exe`) and never blocks.

## Build rules

`qi_add_controller_library` makes `controllers` a core library (`NOUSER`, `NOGDI`, `NOMENUS`) and
force-includes `qi/ui_thread_bans.h`, so a blocking Win32 call is C4995. It links `services` and the
model libraries only, so a component header does not compile here ([services
README](../services/README.md#dependencies)).

Two Semgrep rules cover these sources, tests exempt: `ui-thread-no-blocking`, and
`controllers-no-blocking-calls`, which bans `Workers`' blocking calls, an owned `Workers`,
`ConsoleDispatcher`, and every `native` name and header but the value-only `qi/native/values.h`
(native's include directory reaches controllers through `workers`). The second misses a comment or a
macro inside a qualified name (`qi::/* */native`); check for those in review.

## Topics

| Document | Contents |
|---|---|
| [ProcessesController](docs/processes-controller.md) | The Processes tab: pairs, arrangement, selection, counters; `DotNetTracker` and `FileFactsTracker` |
| [Handle and module controllers](docs/handles-and-modules.md) | `HandlesController`, `ModulesController`, and the lower pane's `ProcessHandlesController` and `ProcessModulesController` with `SelectionQuery` |
| [NetworkController](docs/network-controller.md) | The Network tab and `qi network`: watch, marks, pause, name lookups, counters |

## Controller base

`ControllerBase` keeps, per operation kind, a `workers::Generation` and an in-flight count. An
operation takes `NextGeneration`, and a result is applied only while `IsCurrent` holds. `Enter`
raises the in-flight count and the controller's busy or background count; the `BusyGuard` lowers
them on every exit path ([services README](../services/README.md#operations)).

`MarkStopped` (shutdown step 1) moves every generation on, so a result already queued on the
Dispatcher is dropped. `WhileAlive` wraps a service callback so it does nothing once the
controller is destroyed.

## Notices

A status-bar message is a `Notice` (`notice.h`): a kind the view words from its string table, a
detail, a warning flag and a serial. `ShellController` implements `Notices`; the log, About, symbols
and processes controllers send their results and failures there. A later notice replaces the shown
one. The view dismisses a notice after 8 s by its serial, so a dismissal never clears a later
notice. Turning Verify Signatures on, a Verify Signature and a sort that reads every file give one
too. An operation its controller canceled gives none. The one ERROR_CANCELLED that gives a notice is
a declined administrator prompt (`kRestartDeclined`).

## Running tasks

`RunningTasks` (`tasks.h`) makes the status bar's task list from the controllers' states: handle and
module searches, an Auto-refresh included, a Verify Signature, and the rows whose files are still
read or checked, each with its figures. A search or a check carries its number
(`RunningTask::number`), so a Stop chosen after it ended stops no later one. To add a kind, add it
to `TaskKind`, a line here and a case to `MainWindow::StopTask`. Reads that last a moment, such as a
lower pane query, are not listed.

## ShellController

The main window's controller behind `ShellView`. Under the System theme it reads Windows' app mode
(a background count) at start and on `AppModeChanged`; a newer read drops an older one, and a failed
read keeps the last mode. Without the dark-mode interfaces (`ui_native` probe) the theme is Light,
Dark and System are disabled, and one notice says so.

`RestartAsAdministrator` writes the settings first, since the elevated instance reads the file at
its start, and closes the window only once the new instance's window shows. Both steps are busy, and
`Stop` cancels either. A failed write starts nothing; while saving is disabled, the next restart
goes on without the choice ([services](../services/docs/shell-services.md#settings-flush)). While
another program has the settings file open, each restart is refused with the error. Every failure
is a notice and keeps the window open; a declined prompt's is not a warning. An unelevated run's
state shows the banner until `HideBanner`.

A settings save that fails gives one warning notice, `kSettingsUnsaved`, until a save succeeds,
which clears it; `kSettingsUnsavable` says that nothing is saved for the rest of the run, and
`kSettingsFolderUnusable` and `kSettingsFolderNotOpened` that a run as administrator has no settings
folder, since the local application data folder is not confirmed to be the user's or could not be
opened.

`OpenFileLocation` shows a module's file in its folder through `FileService`, busy, one at a time; a
failure is a warning notice.

| Command | Enabled when |
|---|---|
| Exit, Theme Light | Not stopped |
| Restart as Administrator | Not stopped, not elevated, no restart in flight or done |
| Hide (the banner) | Not stopped, not elevated |
| Open File Location | Not stopped, none in flight |
| Theme Dark, Theme System | Not stopped, the dark-mode interfaces available |
| Find Handle or DLL | Not stopped |
| The toolbar's other commands but Pause Updates (`ProcessesController`) | Never, until the command is implemented and replaces its rule |

## LogController

Behind `LogView`. The new-warnings marker shows while the warning watch reports a WARN or ERROR line
since Show Log last opened. Closing the window drops a read of its lines in flight. The check of
Debug Log File follows the result of the switch, not the click. Save Diagnostics reports the zip's
path. A failed switch, folder or bundle is a warning notice; a failed read for Show Log gives none
and leaves its window without new lines.

| Command | Enabled when |
|---|---|
| Show Log | Not stopped |
| Copy (Show Log) | Not stopped, lines shown |
| Debug Log File, Open Log Folder, Save Diagnostics | Not stopped, none of its own in flight |

## AboutController

Behind `AboutView`. The modal dialog opens at once and fills when the About lines arrive; closing it
first drops them. A failed read or link is a warning notice.

| Command | Enabled when |
|---|---|
| About | Not stopped, no About open |
| Copy Details | Not stopped, About open with its facts |
| Project link | Not stopped, no link opening in flight |

## SymbolsController

Behind `SymbolsView`: Options > Symbols. Test, Clear Cache, Open and OK take the dialog's fields as
typed, trim the spaces around them and read an empty cache field as the default folder. Each checks
the choice first (`services::CheckSymbolChoice`; Clear Cache and Open the cache folder only), and a
refused choice is an outcome the dialog shows, with nothing run. A missing cache folder that a run
as administrator does not create has an outcome of its own (`kCacheNotCreated`). A field change
clears the outcome shown, but for "Testing". OK applies an accepted choice and returns a refused
one's problem, so the dialog stays open. The first server set, over none, gives a notice that symbol
requests go to it. Test is busy and shows "Testing..." until its result; Stop cancels it, and a
canceled Test leaves no outcome. Closing the dialog cancels a Test and drops every result in flight.

| Command | Enabled when |
|---|---|
| Symbols (the menu) | Not stopped, no dialog open |
| Test | Not stopped, dialog open, no Test (a closed dialog's included) or Clear Cache in flight: Clear Cache can delete the PDB a Test found |
| Stop | Not stopped, a Test of this dialog in flight |
| Clear Cache | Not stopped, dialog open, no Test or Clear Cache in flight: a Test can be writing into the cache |
| Open | Not stopped, dialog open, no Open in flight |
| OK | Not stopped, dialog open |

## SignaturesController

Behind `SignaturesView`: the two signature options, saved as they change, and Verify Signature. The
lists' controllers follow the options (`Start`). Nothing is checked by the options alone but the
rows on screen of a list that shows a signature column, and only with Verify Signatures on. Turning
it on while servers are asked gives a notice that says so and names the option that stops it.

Verify Signature runs one check at a time, busy, under the revocation option of the moment. Turning
Check Revocation Online off during an online check starts it again without the servers, with the
same result callback, unless the user canceled it; the old check's answer is dropped, though a check
already inside Windows runs to its end. Its notice names the file, the verdict and the signer, a
warning unless the verdict trusts the signer; a failed check gives its error.

| Command | Enabled when |
|---|---|
| Verify Signatures, Check Revocation Online | Not stopped |
| Verify Signature | Not stopped, none in flight |
| Cancel (Stop in the task list) | Not stopped, one in flight |

## CaptureController

Behind `CaptureView`, over [`CaptureService`](../services/docs/capture.md). It drives `qi capture`;
the window has no view for it. `CaptureState` holds the capture's state, the last failure of a
start, stop or load, whether a load is in flight, and the last export.

| Shown state | From | To |
|---|---|---|
| `kStopped` | The program's start; a stop's result; a failed start; a load's result | A start |
| `kStarting` | `StartCapture`. No event is recorded yet | The start's result |
| `kRunning` | The start's result | A stop, or the capture's own end |
| `kStopping` | `StopCapture` | The stop's result |
| `kEnded` | The capture's own end, with the reason; it stays during and after the stop that follows | The next start |

- A stop while starting cancels the start. When the start won, the controller stops the capture at
  the start's result.
- A capture that ends by itself is stopped here, once and not busy, which stores its last events.
- A failed stop that leaves the capture running keeps its updates and its background count, shows
  the failure and leaves Stop enabled.
- A running capture raises the background count; a start, the user's stop, an export
  and a load are busy.
- An update or a result of an earlier start is dropped.
- Clear empties a stopped capture at once. A running one drops its rows at the merge's next turn:
  the old counts show, and Export is disabled, until an update without `CaptureUpdate::clearing`.
- An export runs beside a capture, one at a time. `ExportState::path` then has where the file is,
  which can be a free name beside a target that could not be replaced. `CancelExport` gives
  `kCanceled`, another error `kFailed`.
- `LoadCapture` shows a capture file in place of the last capture. A failed or canceled load keeps
  the last capture; only a failed one sets `failure`, and `CaptureUpdate::file_refused` when it is
  the output file's. `CancelLoad` ends it.
- `Stop` cancels a start, an export and a load. The program's shutdown stops a running capture.

| Command | Enabled when |
|---|---|
| Start, Load | Not stopped, no capture, no start, stop or load in flight |
| Stop | Not stopped, a start not yet canceled or a running capture, no stop or load in flight |
| Clear, Export | Not stopped, a start or a load has succeeded, no start, stop or load in flight; Export also with no export in flight and no clear still to show |

## Testing

Controller tests drain a `ManualDispatcher` on the test thread, with no sleep. The fakes
(`test/fakes.h`) record the thread of every call; a call off the test thread fails the test in
`TearDown`.

A test class is named for the class it covers. The fakes of the network and counters
services are in `test/network_fakes.h` and `test/counters_fakes.h`.
`BusyCoverageTest` fails on a `Workers` submission site under `src` or `apps` that is missing from
its table ([services README](../services/README.md#busy-coverage)).
