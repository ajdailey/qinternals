#pragma once

#include <cstdint>
#include <string>

#include "qi/common/process_key.h"

namespace qi::capture {

// A process that ran when the capture started.
struct KnownProcess {
  ProcessKey key{};
  std::uint32_t parent_pid = 0;
  std::wstring name{};  // The image's file name.
};

}  // namespace qi::capture
