// Planted: a controller source waits on a completion port. qi/ui_thread_bans.h deprecates
// GetQueuedCompletionStatus, so the build fails with C4995.

namespace qi::planted {

int Wait(void* port) {
  DWORD bytes = 0;
  ULONG_PTR key = 0;
  OVERLAPPED* overlapped = nullptr;
  return GetQueuedCompletionStatus(port, &bytes, &key, &overlapped, INFINITE);
}

}  // namespace qi::planted
