# Processes tab

`ProcessesPage` of [`ui`](../README.md), with its lower pane, columns, highlights and icons.

`ProcessesPage` is the first tab's page: the filter row over an `LVS_OWNERDATA` list view, which
shows the arranged rows `ProcessesController` sends. `LVN_GETDISPINFOW` looks a row up by index and
formats one cell (`CellText`), the icon index and the indent (the row's depth, at most 32 icon
widths). `ShowRows` sends `LVM_SETITEMCOUNT` only for a new row count: the message can wait hundreds
of milliseconds for the GPU. An unchanged count repaints through `InvalidateRect`.

| Cell | Text |
|---|---|
| CPU | Percent of all processors with one decimal, `<0.1` below 0.05; blank at 0 and until two snapshots give a rate |
| Memory % | Private working set of the physical memory available to Windows, one decimal as CPU |
| Network | Send plus receive rate in Mbps, one decimal as CPU, from the counters session while the column shows; "(administrator)" unelevated, "(unavailable)" when the session failed, blank until the rows carry the session's first rate, and for Idle and Interrupts |
| Disk | Read plus write rate in MB/s of 2^20 bytes, one decimal as CPU, from the disk counters session while the column shows; the other texts as Network |
| Memory sizes, byte counts, I/O | Whole K rounded up below 1 M, then M and G with one decimal; I/O is bytes per second, blank at 0 and until known |
| User | `DOMAIN\user`; the SID while the name is looked up or has none |
| Description, Company, Version | The text of the file's version resource; blank until it was read, and for a file without one |
| Verified Signer | `services::SignerText`: the verdict, then the signer, or the verdict alone where it trusts no signer. Blank for a file not checked; the row's description says why: the option off, the check running or stopped, or the image path not read |
| A value whose query failed | The reason: access denied, process exited (only where `OpenProcess` gave `ERROR_INVALID_PARAMETER`), other session (GUI counts), unavailable, or the error code |

## Lower pane

`ProcessesPage` places the lower pane under the list, 40% of the height below the filter row, while
the state's `lower_pane` is on (View > Show Lower Pane, saved). `lower_view`, also saved, names the
view it shows, `HandlesPane` or `ModulesPane`: two windows of one frame (`LowerPane`). Only the one
shown queries ([controllers](../../controllers/docs/handles-and-modules.md#selectionquery)). The
pane has no splitter: its share is fixed.

| View | Columns |
|---|---|
| Handles | Handle, Type with the type icon, Name, Access, Object (an address the system withholds reads "(withheld)") |
| Modules | The Modules tab's but Process and PID; Verified, the last, only while Verify Signatures is on |

The rows of all three lists have a context menu:

| Context menu | Items |
|---|---|
| Process | Show Handles, Show Modules (`ProcessesController::ShowLowerPane`); Verify Signature for a process with a file |
| Handle, in the pane and on the Handles tab | Copy Name: the name or reason as the row shows it |
| Module, in the pane and on the Modules tab | Copy Path: the path as the row shows it, without the mapped file after it, disabled for a process whose modules could not be read; Open File Location, disabled for a row without a drive or UNC path; Verify Signature for a row with a file |

A right click selects the row first. Open File Location runs on a thread of its own
([services](../../services/docs/shell-services.md#launcher-calls)).

## Columns

`ListColumns` (`ListColumnsOf` over `ColumnLayout`; the Network tab's is `NetworkListColumns`)
applies the state's layout, changing only the columns that differ, under a `RedrawPause`: a shown
list scrolls and lays out its header after each step. The Process column is always subitem 0, the
only one that draws an indent and icons; the header's display order follows the layout.

The CPU, Memory %, Disk and Network headers carry the totals of the pair the list shows
(`HeaderTotalText`, `ShowHeaderTotals`), so they freeze while paused: "CPU 12%", "Memory 41%"
(physical memory in use), "Disk 7%" (the disks' mean active time) and "Network 3.2 Mbps" (the
hardware adapters, 10^6 bit/s). A total that is unknown or failed shows the title alone. The default
widths (`column_layout.cpp`, in 96-DPI units) are constants with margin for the widest totals at
100% to 200% scale.

A header drag, a width change or a double click on a divider sends the list's columns to the
controller from a deferred task, since the header reports each before it is done. Widths are saved
at 96 DPI, and a column dragged under 20 of those pixels goes back to 20: only the Columns dialog
hides one.

## File columns

The cells look up what `ProcessesState::files` holds while the list paints; an answer repaints the
list and moves no row. The page names the rows on screen with the icons it asks for, and the
controller reads only their files
([FileFactsTracker](../../controllers/docs/processes-controller.md#filefactstracker)); the lower
pane does the same.

## Highlights and heatmap

A row's category (`snapshot::HighlightCategory`) is its fill, its state icon and its accessible
description, so color is never the only cue. Heatmap Shading replaces the fill per cell. Text must
have a contrast of 4.5 or more on its fill (`row_colors.h`).

The .NET category comes from a background check of the rows on screen
([controllers](../../controllers/docs/processes-controller.md#dotnettracker)), so a row takes its
color once its check is done.

The packed category comes from the headers of the file, read as the file columns are. Its word is
"may be packed", and the row's description names the rule and the section: the signs prove nothing
([pe README](../../pe/README.md#packed-images)).

View > Highlight Colors edits the colors of the theme the window draws, not of both. Its Change
Color posts itself a message before it calls `ColorChooser`: `ChooseColorW` runs its own message
loop, which must not count as one UI task.

## Process icons

`ImageIconCache` owns the list's image list: the generic program icon at index 0, then each
executable's own icon by image path. Only the paths on screen load, on I/O workers in background
mode (`Priority::kLazy`), at most two at a time, so a path that does not answer leaves the other
workers free. The cache holds 512 paths.

The loader is `PrivateExtractIconsW`: it takes the exact size, needs no COM and loads no shell
extension. These keep the generic icon:

- an image without a readable icon, which is not read again, or with a path of `MAX_PATH` characters
  or more;
- a program run from a share (a UNC path or a `DRIVE_REMOTE` root). `native::OnLocalDrive` refuses
  it before any file access: the call does not read the stop token, and a server that does not
  answer would hold the shutdown join past its 5 s bound.

The call cannot be ended. A local path that blocks (a filter driver, a failing disk) or an image
that takes Windows long still holds its load slot, and the join with it.

## Accessibility

The list view and the edit keep their own providers. `AccessibleNames` adds, through dynamic
annotation (`IAccPropServices`), their names and each row's UI Automation `FullDescription`, such as
"Tree level 3, service": the level (not in a flat list), the category, and why a value the
highlights read was not, the .NET check included.

The start-up worker loads `oleacc.dll`, which serves the annotations. The page sets the annotations
in a task of its own after the window's first show and must remove them while the controls exist
(`WM_DESTROY`).
