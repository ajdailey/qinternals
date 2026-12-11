void Bad(HWND window) {
  // ruleid: send-message-in-ui
  SendMessageW(window, WM_CLOSE, 0, 0);
  // ruleid: send-message-in-ui
  ::SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 100, nullptr);
  // ruleid: send-message-in-ui
  SendMessage(window, WM_SETREDRAW, FALSE, 0);
}

void Good(HWND window) {
  // ok: send-message-in-ui
  PostMessageW(window, WM_CLOSE, 0, 0);
  // ok: send-message-in-ui
  dispatcher.Post(Update);
}
