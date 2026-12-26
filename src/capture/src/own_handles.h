#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "qi/capture/open_objects.h"
#include "qi/native/handles.h"

namespace qi::capture::detail {

// An open handle of this process and the name read from it.
struct OwnHandle {
  std::uint64_t value = 0;
  std::wstring name;
};

// The objects `own` refers to, by address, from a handle table read while every one of them was
// open. A handle the table lacks, or gives no address, is left out.
[[nodiscard]] std::vector<OpenObject> ObjectsOf(std::vector<OwnHandle> own,
                                                const std::vector<native::SystemHandle>& table,
                                                std::uint32_t own_pid);

// How many of `objects` still have a handle in `table`: the others were closed meanwhile.
[[nodiscard]] std::size_t StillOpen(const std::set<std::uint64_t>& objects,
                                    const std::vector<native::SystemHandle>& table);

}  // namespace qi::capture::detail
