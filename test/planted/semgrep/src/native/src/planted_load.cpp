// Planted: native code loads a DLL without a search flag. library-load-flags fires here, where
// dynamic-loading-in-native is silent.

#include <windows.h>

const wil::unique_hmodule kPlantedModule(LoadLibraryExW(L"mock.dll", nullptr, 0));
