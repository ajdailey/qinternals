// Planted: a controller source opens the service control manager. qi/ui_thread_bans.h
// deprecates OpenSCManagerW, so the build fails with C4995.

namespace qi::planted {

void* Open() { return OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE); }

}  // namespace qi::planted
