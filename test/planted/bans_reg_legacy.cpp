// Planted: a controller source opens a key through the legacy registry call.
// qi/ui_thread_bans.h deprecates RegOpenKeyW, so the build fails with C4995.

namespace qi::planted {

long Open() {
  HKEY key = nullptr;
  return RegOpenKeyW(HKEY_CURRENT_USER, L"Software", &key);
}

}  // namespace qi::planted
