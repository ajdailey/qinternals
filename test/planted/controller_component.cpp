// Planted: a controller source includes a component header. Services links the component
// PRIVATE, so its include directory never reaches the controller: the build fails with C1083.

#include "qi/planted/component.h"

namespace qi::planted {

int ControllerCall() { return ComponentCall(); }

}  // namespace qi::planted
