// Planted: calls in parentheses after a declared name, in a lambda's capture and in a macro's body.
// nt-calls-in-native, send-message-in-ui and reinterpret-cast-in-native fire on each.

#include <windows.h>

void PlantedForms(HWND window, void* value) {
  const Held closed(NtClose(value));
  Run([sent = SendMessageW(window, WM_NULL, 0, 0)] { Use(sent); });
  const Held cast(reinterpret_cast<int*>(value));
}

#define PLANTED_CLOSE(value) NtClose(value)
#define PLANTED_SEND(window) SendMessageW(window, WM_NULL, 0, 0)
#define PLANTED_CAST(value) reinterpret_cast<int*>(value)
