// Planted: the ui library resolves an export itself instead of through ui_native.
// dynamic-loading-in-native fires on line 5.
#include <windows.h>

FARPROC PlantedResolve(HMODULE module) { return GetProcAddress(module, "DllGetVersion"); }
