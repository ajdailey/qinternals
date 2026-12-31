void Bad() {
  // ruleid: library-load-flags
  LoadLibraryExW(name, nullptr, 0);
  // ruleid: library-load-flags
  ::LoadLibraryExW(name, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  // ruleid: library-load-flags
  wil::unique_hmodule module(LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR));
  // ruleid: library-load-flags
  LoadLibraryExA("mock.dll", nullptr,
                 LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
  // ruleid: library-load-flags
  const HMODULE mock = LoadLibraryW(L"mock.dll");
  // ruleid: library-load-flags
  const auto loader = &::LoadLibraryA;
  // ruleid: library-load-flags
  LoadPackagedLibrary(L"mock.dll", 0);
  // ruleid: library-load-flags
  /* // */ LoadLibrary(name);
  // ruleid: library-load-flags
  wil::unique_hmodule data(LoadLibraryExW(Path(folder, Name(id)).c_str(), nullptr, kFlags));
}

// ok: library-load-flags
#pragma deprecated(LoadLibraryW, LoadLibraryA)

void Good() {
  // ok: library-load-flags
  loaded.reset(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  // ok: library-load-flags
  const HMODULE strings = ::LoadLibraryExW(L"mock.dll", nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
  // ok: library-load-flags
  Log(L"LoadLibraryW failed for {}", path);
  // ok: library-load-flags
  // A comment may name LoadLibraryW(.
  // ok: library-load-flags
  load.error(L"LoadLibraryExW", path, code);
}
