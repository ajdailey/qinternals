// Planted: native code opens and ends a thread and calls the network.
// process-changes-in-named-files names this file; process-opens-in-native and network-in-native
// exclude its directory. All three stay silent.

#include <winsock2.h>

void PlantedThread(DWORD id) {
  const wil::unique_handle opened(OpenThread(THREAD_TERMINATE, FALSE, id));
  TerminateThread(opened.get(), 0);
}
