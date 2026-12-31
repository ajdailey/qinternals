// Planted: start-up enables a privilege. privileges-in-named-files names this file and stays
// silent.

#include "qi/native/scoped_privilege.h"

void PlantedEnable() {
  const auto debug = qi::native::ScopedPrivilege::Enable(qi::native::Privilege::kDebug);
}
