void Bad() {
  // ruleid: no-max-path-buffers
  std::array<wchar_t, MAX_PATH> name{};
  // ruleid: no-max-path-buffers
  wchar_t folder[MAX_PATH + 1];
  // ruleid: no-max-path-buffers
  std::wstring path(MAX_PATH, L'\0');
  // ruleid: no-max-path-buffers
  constexpr DWORD kChars = MAX_PATH + 1;
  // ruleid: no-max-path-buffers
  path.resize(MAX_PATH);
  // ruleid: no-max-path-buffers
  auto other = std::wstring(MAX_PATH * 2, L'\0');
}

void Good() {
  // ok: no-max-path-buffers
  if (path.size() >= MAX_PATH) {
  }
  // ok: no-max-path-buffers
  if (path.size() == MAX_PATH) {
  }
  // ok: no-max-path-buffers
  std::wstring grown(needed, L'\0');
  // ok: no-max-path-buffers
  Log(L"longer than [MAX_PATH]");
  // ok: no-max-path-buffers
  // A comment may name wchar_t name[MAX_PATH].
}
