// Planted: a snapshot source resolves a function at run time, by a call and by taking the
// loader's address. dynamic-loading-in-native fires on both.

#include <windows.h>

FARPROC PlantedResolve() {
  return GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetForegroundWindow");
}

const auto kPlantedLoader = &LoadLibraryW;
