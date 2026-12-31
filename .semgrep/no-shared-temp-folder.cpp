void Bad() {
  // ruleid: no-shared-temp-folder
  GetTempPathW(size, buffer);
  // ruleid: no-shared-temp-folder
  GetTempPath2W(size, buffer);
  // ruleid: no-shared-temp-folder
  GetTempFileNameW(folder, L"qi", 0, name);
  // ruleid: no-shared-temp-folder
  const fs::path folder = std::filesystem::temp_directory_path();
  // ruleid: no-shared-temp-folder
  const char* name = tmpnam(nullptr);
}

void Good() {
  // ok: no-shared-temp-folder
  const test_support::ScopedTempDir folder;
  // ok: no-shared-temp-folder
  Log(L"GetTempPathW failed");
  // ok: no-shared-temp-folder
  // A comment may name GetTempPathW(.
}
