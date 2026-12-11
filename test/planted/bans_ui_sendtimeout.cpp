// Planted: a ui source sends to a window with a timeout. qi/ui_thread_bans.h deprecates
// SendMessageTimeoutW in its ui-only branch, so the build fails with C4995.

namespace qi::planted {

long long Send(HWND window) {
  DWORD_PTR result = 0;
  return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 100, &result);
}

}  // namespace qi::planted
