// Planted: a controller source reads the state of a signature check. qi/ui_thread_bans.h deprecates
// WTHelperProvDataFromStateData, so the build fails with C4995.

namespace qi::planted {

bool HasState(void* state) { return WTHelperProvDataFromStateData(state) != nullptr; }

}  // namespace qi::planted
