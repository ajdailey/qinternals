// The clean counterpart for WIL. In a core library it compiles under NOUSER; in a ui library
// WIL's inline waits and registry calls are in an external header, so the bans' C4995 does not
// reach them.

#include <wil/resource.h>

namespace qi::planted {

bool CleanWil() {
  const wil::unique_handle handle;
  return static_cast<bool>(handle);
}

}  // namespace qi::planted
