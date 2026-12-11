// Planted: a ui source waits for a handle or a message. qi/ui_thread_bans.h deprecates
// MsgWaitForMultipleObjects in its ui-only branch, so the build fails with C4995.

namespace qi::planted {

unsigned long Wait(void* handle) {
  return MsgWaitForMultipleObjects(1, &handle, FALSE, INFINITE, QS_ALLINPUT);
}

}  // namespace qi::planted
