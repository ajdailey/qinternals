// ruleid: no-undef-core-definitions
#undef NOUSER
// ruleid: no-undef-core-definitions
#  undef NOGDI
// ruleid: no-undef-core-definitions
#undef NOMENUS
#include <windows.h>

// ok: no-undef-core-definitions
#undef NOMINMAX
// ok: no-undef-core-definitions
#ifndef NOUSER
#endif
