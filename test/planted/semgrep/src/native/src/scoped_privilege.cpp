// Planted: the privilege owner's own call. privileges-in-named-files names this file and stays
// silent.

#include <windows.h>

void PlantedAdjust(HANDLE token, TOKEN_PRIVILEGES& change) {
  AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr);
}
