#pragma once

#include <windows.h>
// combaseapi.h needs windows.h first, and WIL's cookie type needs it.
#include <combaseapi.h>
// After them.
#include <wil/resource.h>

#include "qi/common/expected.h"
#include "qi/common/log_sink.h"

namespace qi::ui {

// The COM security of an elevated run; an unelevated one keeps COM's defaults and gets an empty
// cookie. A run whose rights are unknown counts as elevated, with a WARN.
//
// - Calls into the process come only from its user, SYSTEM and the administrators, at medium
//   integrity or above.
// - Servers may identify the process but not act for it.
// - EOAC_NO_CUSTOM_MARSHAL: a class unmarshals an object here only when it is in Ole32.dll,
//   ComAdmin.dll, ComSvcs.dll or Es.dll or is registered under CATID_MARSHALER.
//
// Call it before anything else in the process uses COM: Windows takes the setting once. A failure
// is logged at WARN and leaves COM's defaults. The setting lives while COM does, which the returned
// cookie keeps.
[[nodiscard]] wil::unique_mta_usage_cookie RestrictCom(const Result<bool>& elevated, LogSink& log);

}  // namespace qi::ui
