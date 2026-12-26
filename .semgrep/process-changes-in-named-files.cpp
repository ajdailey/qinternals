void Bad() {
  // ruleid: process-changes-in-named-files
  DuplicateHandle(process, handle, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
  // ruleid: process-changes-in-named-files
  constexpr DWORD kOptions = DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE;
  // ruleid: process-changes-in-named-files
  WriteProcessMemory(process, address, &value, sizeof(value), nullptr);
  // ruleid: process-changes-in-named-files
  void* block = VirtualAllocEx(process, nullptr, size, MEM_COMMIT, PAGE_READWRITE);
  // ruleid: process-changes-in-named-files
  CreateRemoteThread(process, nullptr, 0, entry, module, 0, nullptr);
  // ruleid: process-changes-in-named-files
  const auto end = &TerminateProcess;
  // ruleid: process-changes-in-named-files
  ::TerminateThread(thread, 0);
  // ruleid: process-changes-in-named-files
  QueueUserAPC(call, thread, 0);
}

// ok: process-changes-in-named-files
#pragma deprecated(TerminateProcess, TerminateThread)

void Good() {
  // ok: process-changes-in-named-files
  ReadProcessMemory(process, address, &value, sizeof(value), nullptr);
  // ok: process-changes-in-named-files
  Terminable worker(L"names");
  // ok: process-changes-in-named-files
  Log(L"TerminateProcess({})", pid);
  // ok: process-changes-in-named-files
  // A comment may name WriteProcessMemory(.
}
