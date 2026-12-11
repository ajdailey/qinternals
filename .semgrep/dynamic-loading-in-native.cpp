void Bad() {
  // ruleid: dynamic-loading-in-native
  HMODULE user = LoadLibraryW(L"user32.dll");
  // ruleid: dynamic-loading-in-native
  const auto load = ::LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  // ruleid: dynamic-loading-in-native
  auto* query = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject");
  // ruleid: dynamic-loading-in-native
  const auto loader = &LoadLibraryW;
  // ruleid: dynamic-loading-in-native
  LdrLoadDll(nullptr, nullptr, &name, &module);
  // ruleid: dynamic-loading-in-native
  LdrGetProcedureAddress(module, &name, 0, &address);
  // ruleid: dynamic-loading-in-native
  /* // */ auto* close = GetProcAddress(module, kCloseName);
}

// ok: dynamic-loading-in-native
#pragma deprecated(LoadLibraryW, LoadLibraryExW)

void Good() {
  // ok: dynamic-loading-in-native
  const HINSTANCE instance = GetModuleHandleW(nullptr);
  // ok: dynamic-loading-in-native
  const auto name = native::QueryObjectName(handle);
  // ok: dynamic-loading-in-native
  Log(L"LoadLibraryW failed for {}", path);
  // ok: dynamic-loading-in-native
  // A comment may name GetProcAddress(.
}
