#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace qi::capture {

// The name of the registry key whose control block was at `block` at `time`.
struct KeyBlockName {
  std::uint64_t block = 0;
  std::int64_t time = 0;  // Performance counter.
  std::wstring name;      // NT key name.
};

// The control blocks of the keys that were in use while the capture's sessions ran.
struct KeyBlockNames {
  std::vector<KeyBlockName> names;
  // Why there are none, for the log; empty when every one was read.
  std::wstring incomplete{};
};

}  // namespace qi::capture
