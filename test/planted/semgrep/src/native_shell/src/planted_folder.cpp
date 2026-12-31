// Planted: run-time resolution of a shell export and a cast inside native_shell\src.
#include <windows.h>

void PlantedFolder() {
  using GetFolder = HRESULT(WINAPI*)(const GUID&, DWORD, HANDLE, PWSTR*);
  const HMODULE shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  static_cast<void>(reinterpret_cast<GetFolder>(GetProcAddress(shell, "SHGetKnownFolderPath")));
}
