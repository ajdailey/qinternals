// Planted: a ui source waits in COM. qi/ui_thread_bans.h deprecates CoWaitForMultipleHandles in
// its ui-only branch, so the build fails with C4995.

namespace qi::planted {

long Wait(void* handle) {
  unsigned long index = 0;
  return CoWaitForMultipleHandles(0, INFINITE, 1, &handle, &index);
}

}  // namespace qi::planted
