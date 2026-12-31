# Processes tab

`ProcessesPage` of [`ui`](../README.md), with its lower pane, columns, highlights and icons.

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

## Lower pane

`ProcessesPage` places the lower pane under the list, 40% of the height below the filter row, while
the state's `lower_pane` is on (View > Show Lower Pane, saved). `lower_view`, also saved, names the
view it shows, `HandlesPane` or `ModulesPane`: two windows of one frame (`LowerPane`), of which
`MainWindow::PlaceLowerPane` gives the page one. `MainWindow` passes the selection and the snapshot
number (`ProcessesState::snapshot`) to both views' controllers; only the one shown queries
([controllers](../../controllers/docs/handles-and-modules.md#selectionquery)). The pane's title
names the process and the query's state. The pane has no splitter: its share is fixed.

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
shown before. Open File Location runs on a thread of its own
([services](../../services/docs/shell-services.md#launcher-calls)).

## Columns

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

## File columns

The cells look up what `ProcessesState::files` holds while the list paints; an answer repaints the list
and moves no row. The page names the rows on screen with the icons it asks for, and the controller reads
only their files
([FileFactsTracker](../../controllers/docs/processes-controller.md#filefactstracker)); the lower
pane reports its rows on screen the same way (`LowerPane::ReportOnScreen`). Turning Verify
Signatures on shows Verified Signer. Verify Signature gives its result as a status-bar notice with
the verdict and the signer, and in the column when that shows.

## Highlights and heatmap

A row's category (`snapshot::HighlightCategory`) is its fill, its state icon and its accessible
description, so color is never the only cue. Heatmap Shading replaces the fill per cell, by the
square root of the value's fraction, so a few percent show. Text that would have a contrast under
4.5 on its fill is black or white instead; the gray of a row the filter dims moves only as far as
that contrast needs (`snapshot::DimmedText`).

The .NET category comes from a background check of the rows on screen
([controllers](../../controllers/docs/processes-controller.md#dotnettracker)), which the page names
with the icons it asks for: a row takes its color once its check is done. The check's accuracy is
not measured ([snapshot README](../../snapshot/README.md#net-check)).

The packed category comes from the headers of the file, read as the file columns are. Its word is "may be
packed", and the row's description names the rule and the section: the signs prove nothing
([pe README](../../pe/README.md#packed-images)).

View > Highlight Colors edits the colors of the theme the window draws, not of both. Its Change
Color posts itself a message before it calls `ColorChooser`: `ChooseColorW` runs its own message
loop, which must not count as one UI task.

## Process icons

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

## Accessibility

The list view and the edit keep their own providers. `AccessibleNames` adds, through dynamic
annotation (`IAccPropServices`), their names and each row's UI Automation `FullDescription`, such as
"Tree level 3, service": the level (not in a flat list), the category, and why a value the
highlights read was not, the .NET check included. The description is computed when a client reads it;
`ui_native::RowOfAnnotatedChild` decodes the row. MSAA's description is the list's own, the text of
the row's other columns.

The start-up worker loads `oleacc.dll`, which serves the annotations, and a cookie of the
multithreaded apartment keeps COM from freeing it. The page sets the annotations in a task of its
own after the window's first show and must remove them while the controls exist (`WM_DESTROY`).
