# Theme and icons

How [`ui`](../README.md) switches between Light and Dark, and where its icons come from.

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
