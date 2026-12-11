#pragma once

#include "layouts/system_information.h"
#include "probes/probe_list.h"

namespace qi::native::probes {

// The class 5 probe's check of `offsets` against this process: available, or the first field
// that disagrees with the documented reads, named in the reason. One retry.
[[nodiscard]] Outcome CheckSystemProcessOffsets(const layouts::SystemProcessOffsets& offsets);

}  // namespace qi::native::probes
