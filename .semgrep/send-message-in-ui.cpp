void Bad(HWND window) {
  // ruleid: send-message-in-ui
  SendMessageW(window, WM_CLOSE, 0, 0);
  // ruleid: send-message-in-ui
  ::SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 100, nullptr);
  // ruleid: send-message-in-ui
  SendMessage(window, WM_SETREDRAW, FALSE, 0);
  // ruleid: send-message-in-ui
  const Result sent(SendMessageW(window, message, first, second));
  // ruleid: send-message-in-ui
  Run([sent = SendMessageW(window, message, 0, 0)] { Use(sent); });
  // ruleid: send-message-in-ui
  if (SendDlgItemMessageW(window, id, message, 0, 0) == 0) {
  }
  // ruleid: send-message-in-ui
  const auto send = &::SendMessageW;
}

void Good(HWND window) {
  // ok: send-message-in-ui
  Log(L"SendMessageW failed");
  // ok: send-message-in-ui
  // A comment may name SendMessageW(.
  // ok: send-message-in-ui
  PostMessageW(window, WM_CLOSE, 0, 0);
  // ok: send-message-in-ui
  dispatcher.Post(Update);
}

// ruleid: send-message-in-ui
#define QI_MOCK_SEND(window) SendMessageW(window, WM_CLOSE, 0, 0)

// ruleid: send-message-in-ui
Mock::Mock(HWND window) : sent_(SendMessageW(window, WM_NULL, 0, 0)) {}

// ok: send-message-in-ui
#pragma deprecated(SendMessageTimeoutW, SendMessageTimeoutA)
