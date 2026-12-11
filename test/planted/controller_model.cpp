// The clean counterpart of controller_component.cpp: a controller includes a model header that
// services links PUBLIC.

#include "qi/planted/component_model.h"

namespace qi::planted {

int ModelValue() { return ComponentValue{}.value; }

}  // namespace qi::planted
