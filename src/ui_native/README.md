# ui_native

The ui native-access library: the undocumented Windows interfaces the GUI's dark mode and its row
descriptions use; the exports are resolved at run time and probed once at start. The ui library is
the one target that links it (`qi_allow_ui_native`); `qi_check_mvc` fails configure on a link from
any other target but this library's tests. Semgrep `dynamic-loading-in-native` and
`reinterpret-cast-in-native` allow `LoadLibrary*`, `GetProcAddress` and `reinterpret_cast` in
`src/ui_native/src` as in `src/native/src`. It is a ui library without the UI-thread bans: its probe
loads `uxtheme.dll` on a worker.

## Interfaces

| Interface | Used for | Without it |
|---|---|---|
| uxtheme ordinal 133, `AllowDarkModeForWindow` | Dark scroll bars on a control with a dark theme | Light only (below) |
| uxtheme ordinal 135, `SetPreferredAppMode` (build 18362 and later) | Pop-up menus forced dark or light | Light only |
| uxtheme ordinal 136, `FlushMenuThemes` | Pop-up menus opened after a switch take the new side | Light only |
| `WM_UAHDRAWMENU` (0x91), `WM_UAHDRAWMENUITEM` (0x92) and their structures | The dark menu bar (`DecodeMenuBarMessage`) | A message that never arrives leaves the native light bar |
| Child ids 16, 32, 48 and so on for a list view's rows, in UI Automation's calls to an annotation server | Each process row's description (`RowOfAnnotatedChild`) | Another id gives no description |

`ProbeDarkMode` loads `uxtheme.dll` from System32 (kept until the `App` is destroyed; a failed probe
frees it), resolves the three ordinals, and on build 18362 or later calls `SetPreferredAppMode` with
the default mode once and checks the previous mode it returns. It returns one `DarkMode`
implementation, chosen once: `UxthemeDarkMode`, or `UnavailableDarkMode`, whose calls do nothing,
with the reason in its `ProbeResult`. Without the ordinals the program offers Light only
(`ShellController`), so no window is half dark. The result joins the probe report in the diagnostics
bundle.

`DecodeMenuBarMessage` returns documented types (the menu, the DC, the item's `DRAWITEMSTRUCT` and
position); no undocumented structure leaves the library.

`CommonControlsVersion` reads comctl32's `DllGetVersion` (documented) for About's Common Controls
line; it lives here because it resolves the export at run time.

## Testing

`qi_ui_native_native_access_test` (ctest label `native-access`), with no window but a
message-only one:

| Test | Covers |
|---|---|
| `DarkModeTest` | The ordinals probe available on this build and their calls run; build 17763 and an unknown build report unavailable with calls that do nothing |
| `MenuBarTest` | Other messages and a null parameter decode to nothing; the two messages themselves arrive only with a menu bar (the GUI lane's menu-bar pixel checks) |
| `ListRowsTest` | Each sixteenth id is a row; 0, MSAA's ids and the ids between are none. The ids themselves: `UiaNamesTest` in the GUI lane |
| `CommonControlsTest` | The version reads as `major.minor.build` |
