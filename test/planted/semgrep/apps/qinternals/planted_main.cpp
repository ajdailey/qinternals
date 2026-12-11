// Planted: the GUI program's own sources run on the UI thread. ui-thread-no-blocking fires on the
// join; send-message-in-ui stays silent (UI code may send to its own controls).

#include <windows.h>

void PlantedMain(HWND window, auto& worker) {
  SendMessageW(window, WM_SETREDRAW, FALSE, 0);
  worker.join();
}
