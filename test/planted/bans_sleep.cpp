// Planted: a controller source calls Sleep. qi/ui_thread_bans.h deprecates it, so the build
// fails with C4995.

namespace qi::planted {

void Pause() { Sleep(1); }

}  // namespace qi::planted
