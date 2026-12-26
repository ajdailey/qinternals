void Bad() {
  // ruleid: process-opens-in-native
  const wil::unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  // ruleid: process-opens-in-native
  HANDLE const other = ::OpenProcess(access, FALSE, pid);
  // ruleid: process-opens-in-native
  thread.reset(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid));
  // ruleid: process-opens-in-native
  if (DuplicateHandle(from, handle, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS) ==
      0) {
  }
  // ruleid: process-opens-in-native
  ::DuplicateHandle(from, handle, GetCurrentProcess(), &copy, 0, FALSE, 0);
  // ruleid: process-opens-in-native
  const wil::unique_handle mine(OpenProcess(kAccess, FALSE, GetCurrentProcessId()));
  // ruleid: process-opens-in-native
  OpenProcess(AccessOf("mock"),  // The least the call needs.
              FALSE, pid);
}

void Good() {
  // ok: process-opens-in-native
  const auto opened = OpenProcess(process, native::ProcessAccess::kQueryLimitedAndVmRead);
  // ok: process-opens-in-native
  const auto held = native::ProcessHandle::Open(pid, native::ProcessAccess::kQueryLimited);
  // ok: process-opens-in-native
  Log(L"OpenProcess({}, FALSE, 4)", pid);
  // ok: process-opens-in-native
  // OpenProcess(access, FALSE, pid) in a comment.
}
