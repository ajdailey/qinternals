// Planted: run-time resolution of a uxtheme export and a cast inside ui_native\src.
// dynamic-loading-in-native and reinterpret-cast-in-native stay silent here (directory exclude).
#include <windows.h>

FARPROC PlantedOrdinal() {
  const HMODULE module = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  return reinterpret_cast<FARPROC>(GetProcAddress(module, "DllGetVersion"));
}
