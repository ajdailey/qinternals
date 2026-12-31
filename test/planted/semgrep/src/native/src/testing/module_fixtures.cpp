// Planted: a test fixture loads a module without a search flag. library-load-flags names this file
// and stays silent.

#include <windows.h>

const wil::unique_hmodule kPlantedModule(LoadLibraryExW(L"mock.dll", nullptr, 0));
