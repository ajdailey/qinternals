void Bad() {
  // ruleid: write-opens-refuse-links
  CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
              nullptr);
  // ruleid: write-opens-refuse-links
  wil::unique_hfile file(CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                     OPEN_ALWAYS, 0, nullptr));
  // ruleid: write-opens-refuse-links
  ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING, kFlags, nullptr);
  // ruleid: write-opens-refuse-links
  file.reset(CreateFileA(name, GENERIC_WRITE, 0, nullptr, fresh ? CREATE_ALWAYS : OPEN_EXISTING, 0,
                         nullptr));
}

void Good() {
  // ok: write-opens-refuse-links
  file.reset(CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  // ok: write-opens-refuse-links
  file.reset(
      CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
  // ok: write-opens-refuse-links
  file.reset(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
}
