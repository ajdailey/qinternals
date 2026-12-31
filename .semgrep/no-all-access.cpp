void Bad() {
  // ruleid: no-all-access
  OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
  // ruleid: no-all-access
  OpenThread(THREAD_ALL_ACCESS, FALSE, tid);
  // ruleid: no-all-access
  OpenProcessToken(process, TOKEN_ALL_ACCESS, &token);
  // ruleid: no-all-access
  constexpr DWORD kAccess = MAXIMUM_ALLOWED;
  // ruleid: no-all-access
  OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  // ruleid: no-all-access
  OpenServiceW(manager, name, SERVICE_ALL_ACCESS);
}

void Good() {
  // ok: no-all-access
  OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  // ok: no-all-access
  const DWORD mask = FILE_ALL_ACCESS;
  // ok: no-all-access
  Log(L"PROCESS_ALL_ACCESS refused");
  // ok: no-all-access
  // A comment may name MAXIMUM_ALLOWED.
}
