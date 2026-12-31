# native_shell

The COM and shell calls that core code needs, behind QInternals' own types. The library is core, but
compiled without `NOUSER`, `NOGDI` and `NOMENUS`, which the COM and shell headers do not allow.

| Header | Contents |
|---|---|
| `known_folder.h` | The user's local application data folder |

- A target links it only when `qi_allow_native_shell` names it; `qi_check_mvc` fails configure on any
  other link.
- Every COM and shell function is resolved at run time (`LoadLibraryExW` from System32), so `qi.exe`
  imports neither `shell32` nor `ole32`, and the import check of core programs covers this library.
- No function here makes a window.

`qi_native_shell_test` holds its tests.
