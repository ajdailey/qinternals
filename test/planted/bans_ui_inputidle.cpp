// Planted: a ui source waits for another process to go idle. qi/ui_thread_bans.h deprecates
// WaitForInputIdle in its ui-only branch, so the build fails with C4995.

namespace qi::planted {

unsigned long Wait(void* process) { return WaitForInputIdle(process, INFINITE); }

}  // namespace qi::planted
