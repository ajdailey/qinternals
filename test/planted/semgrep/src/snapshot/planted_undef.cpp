// Planted: a core source restores the UI declarations before including windows.h.
// no-undef-core-definitions fires.

#undef NOUSER
#include <windows.h>

void PlantedUndef() {}
