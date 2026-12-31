#pragma once

#include <windows.h>
// combaseapi.h needs windows.h first.
#include <combaseapi.h>
#include <objidl.h>
// After it.
#include <wil/resource.h>

#include "qi/common/expected.h"

namespace qi::ui {

// Who may call into this process through COM: its user, SYSTEM and the administrators, from this
// computer, and none of them from below medium integrity.
[[nodiscard]] Result<wil::unique_hlocal_security_descriptor> ComCallers();

// `callers` in the absolute form, which alone CoInitializeSecurity takes. It points into `callers`.
[[nodiscard]] Result<SECURITY_DESCRIPTOR> AbsoluteForm(PSECURITY_DESCRIPTOR callers);

// COM unmarshals here only classes of its own and those registered as marshalers.
inline constexpr DWORD kComCapabilities = EOAC_NO_CUSTOM_MARSHAL;

}  // namespace qi::ui
