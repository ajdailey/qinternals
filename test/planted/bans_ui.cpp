// Planted: a ui source waits on a handle. qi/ui_thread_bans.h deprecates WaitForSingleObject,
// so the build fails with C4995.

namespace qi::planted {

unsigned long Wait(void* handle) { return WaitForSingleObject(handle, INFINITE); }

}  // namespace qi::planted
