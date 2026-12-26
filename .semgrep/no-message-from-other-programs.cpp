void Bad() {
  // ruleid: no-message-from-other-programs
  ChangeWindowMessageFilterEx(window, WM_APP, MSGFLT_ALLOW, nullptr);
  // ruleid: no-message-from-other-programs
  ChangeWindowMessageFilter(WM_APP, MSGFLT_ADD);
  // ruleid: no-message-from-other-programs
  if (message == WM_COPYDATA) {
  }
  // ruleid: no-message-from-other-programs
  DragAcceptFiles(window, TRUE);
  // ruleid: no-message-from-other-programs
  if (message == WM_DROPFILES) {
  }
}

void Good() {
  // ok: no-message-from-other-programs
  if (message == WM_COPY) {
  }
  // ok: no-message-from-other-programs
  Log(L"WM_COPYDATA ignored");
  // ok: no-message-from-other-programs
  // A comment may name WM_COPYDATA.
}
