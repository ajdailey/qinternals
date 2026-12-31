# Handles and Modules tabs

`SearchPage`, `HandlesPage` and `ModulesPage` of [`ui`](../README.md).

`HandlesPage` and `ModulesPage` are the third and fourth tabs' pages, made when their tab is first
selected. Both are a `SearchPage`: the Find bar (Find, the `.*` toggle, the page's filters, Search,
Cancel), the snapshot row (Refresh, the snapshot's time, Auto-refresh, the row count, and the reason
a regular expression is refused, as typed), an `LVS_OWNERDATA` list and the progress row.

The Find bar and the snapshot row wrap (`LayoutRows`). At the window's least size (480 by 480 px at
96 DPI) every control must be whole, and the list must have its header and at least three rows under
the elevation banner.

| | Handles | Modules |
|---|---|---|
| Filters | Type, Unnamed | Mapped views (on), Relocated only, Verify, Not verified only (enabled with Verify) |
| Columns | Process, PID, Handle, Type with the type icon, Name | Process, PID, Base, Size, Kind, Path, Verified, Architecture, Relocation, Load Count, Load Reason |
| Rows arrive | In batches, with a percentage and a progress bar | Once, sorted, when the search completes; the rows before stay until then. With Verify, the progress row counts the files checked, with a bar |
| A row without its data | The reason in the Name cell | The loader reason in Load Count and Load Reason, worded as `qi modules -v`; a process whose modules could not be read has one row with the reason in Path |

- Rows: a page shows the controller's vector and keeps no copy. The list shows the rows in the order
  found until a sort made on a worker gives each display row its row. Handle rows appended after a
  sort follow it in the order found.
- Selection and scroll: `ListAnchor` keeps the selected and the top row by identity (`ListRowKey`:
  the process, then the handle value and object, or the module's base and size) across a sort, an
  Auto-refresh, a Search or Refresh and the lower pane's requery. A new result must set its count
  and order at once, with one `ListAnchor`, or the top row is lost.
- Process icons: the page looks a row's process up in the snapshot the Processes tab last arranged
  for its image path, and `ImageIconCache` loads the icons on screen. A process missing from that
  snapshot keeps the generic icon.
- Names and paths: the drive form, or the NT form under Show NT Paths.
- A module whose path names another file than the mapped one has the mapped file after it in the
  Path cell ([services](../../services/docs/module-service.md#mapped-file)), and in the row's
  description, since the cell can be cut.
- Verified is blank for a file that was not checked, with the reason in the row's description. Not
  verified only is named for what it leaves in: unsigned, untrusted and unknown alike.
- Processes not read: their rows show while neither a pattern nor Relocated only filters the list,
  since they have no path to match; the progress row counts them after every search.
- Accessibility: a control without a text of its own needs an accessible name. A row's reason is its
  UI Automation description. The pattern's refusal is a polite live region
  (`AccessibleNames::Live`), announced as it changes.
- The Type and Auto-refresh lists are set only when their value changes, and not while open.
