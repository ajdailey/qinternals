#pragma once

#include <cstddef>

#include "qi/services/handle_service.h"

namespace qi::services::detail {

// The memory of the rows a handle search found. 500,000 handles, all of a large server, take some
// 300 MiB; one program can hold many handles to one object with a name of 64 KiB.
class FoundBytes {
 public:
  static constexpr std::size_t kMost = std::size_t{1} << 30;

  explicit FoundBytes(std::size_t most = kMost) noexcept : most_(most) {}

  // Counts `row`; false when all together take more than the limit.
  [[nodiscard]] bool Add(const FoundHandle& row) noexcept {
    bytes_ += sizeof(FoundHandle) + ((row.process_name.size() + row.type.size() + row.name.size() +
                                      row.nt_name.size() + row.detail.size()) *
                                     sizeof(wchar_t));
    return bytes_ <= most_;
  }

 private:
  std::size_t most_;
  std::size_t bytes_ = 0;
};

}  // namespace qi::services::detail
