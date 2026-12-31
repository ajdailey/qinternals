# Handles and Modules tabs

`SearchPage`, `HandlesPage` and `ModulesPage` of [`ui`](../README.md).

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
  cell ([services](../../services/docs/module-service.md#mapped-file)), and in the row's
  description, since the cell can be cut.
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
