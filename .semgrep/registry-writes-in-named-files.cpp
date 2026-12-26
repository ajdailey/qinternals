void Bad() {
  // ruleid: registry-writes-in-named-files
  RegSetValueExW(key, L"Mock", 0, REG_DWORD, data, size);
  // ruleid: registry-writes-in-named-files
  ::RegSetKeyValueW(key, nullptr, L"Mock", REG_DWORD, data, size);
  // ruleid: registry-writes-in-named-files
  RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
  // ruleid: registry-writes-in-named-files
  RegDeleteTreeW(HKEY_CURRENT_USER, path);
  // ruleid: registry-writes-in-named-files
  RegDeleteValueW(key, L"Mock");
  // ruleid: registry-writes-in-named-files
  SHSetValueW(HKEY_CURRENT_USER, path, L"Mock", REG_DWORD, data, size);
  // ruleid: registry-writes-in-named-files
  const auto remove = &RegDeleteKeyExW;
}

// ok: registry-writes-in-named-files
#pragma deprecated(RegSetValueExW, RegCreateKeyExW)

void Good() {
  // ok: registry-writes-in-named-files
  RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key);
  // ok: registry-writes-in-named-files
  RegQueryValueExW(key, L"Mock", nullptr, &type, data, &size);
  // ok: registry-writes-in-named-files
  const std::wstring_view operation = L"RegSetValue";
  // ok: registry-writes-in-named-files
  // A comment may name RegSetValueExW(.
}
