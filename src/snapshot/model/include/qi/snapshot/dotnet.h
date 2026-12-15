#pragma once

#include <map>
#include <string>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"

namespace qi::snapshot {

// A process to check for .NET.
struct DotNetQuery {
  ProcessKey process{};
  // Its main image, Win32 form: the read's error when it failed, empty when it was not read.
  Result<std::wstring> image_path{};
};

// Whether each process checked runs .NET (DotNetDetector): true with evidence of it, false without,
// and an error when the evidence could not be read, so the process is neither.
using DotNetResults = std::map<ProcessKey, Result<bool>>;

// `process`'s result in `results`; null when it has none, or for null `results`.
[[nodiscard]] inline const Result<bool>* FindDotNet(const DotNetResults* results,
                                                    const ProcessKey& process) {
  if (results == nullptr) {
    return nullptr;
  }
  const auto found = results->find(process);
  return found == results->end() ? nullptr : &found->second;
}

}  // namespace qi::snapshot
