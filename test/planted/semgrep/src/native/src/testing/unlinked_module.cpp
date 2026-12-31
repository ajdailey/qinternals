// Planted: a test fixture writes process memory. process-changes-in-named-files names this file and
// stays silent.

#include <windows.h>

void PlantedWrite(void* at, void* value) {
  WriteProcessMemory(GetCurrentProcess(), at, value, sizeof(value), nullptr);
}
