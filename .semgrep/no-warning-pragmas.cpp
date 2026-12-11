// ruleid: no-warning-pragmas
#pragma warning(disable : 4995)
// ruleid: no-warning-pragmas
#pragma warning(suppress : 4995)
// ruleid: no-warning-pragmas
#  pragma warning(push, 0)
// ruleid: no-warning-pragmas
#define QUIET __pragma(warning(disable : 4100))
// ruleid: no-warning-pragmas
_Pragma("warning(disable : 4996)")
// ruleid: no-warning-pragmas
#pragma \
    warning(disable : 4995)
// ruleid: no-warning-pragmas
#pragma prefast(suppress : 6001)
// ruleid: no-warning-pragmas
#pragma system_header
// ruleid: no-warning-pragmas
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
// ruleid: no-warning-pragmas
#pragma GCC diagnostic ignored "-Wunused"
// ruleid: no-warning-pragmas
_Pragma("clang diagnostic push")
// ruleid: no-warning-pragmas
[[gsl::suppress("type.1")]] void Cast();
// ruleid: no-warning-pragmas
[[using gsl: suppress(bounds.4)]] void Index();

// ok: no-warning-pragmas
#pragma once
// ok: no-warning-pragmas
#pragma deprecated(Sleep)
// ok: no-warning-pragmas
#pragma comment(lib, "advapi32.lib")
// ok: no-warning-pragmas
[[nodiscard]] int Value();
// ok: no-warning-pragmas
class [[gsl::Pointer]] View;
