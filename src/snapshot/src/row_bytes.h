#pragma once

#include <cstddef>
#include <span>

#include "qi/snapshot/module_snapshot.h"

namespace qi::snapshot::detail {

// The memory of a module snapshot's rows, all processes together. 1,000 processes with 300 modules
// each and paths of 200 characters take some 400 MiB.
class RowBytes {
 public:
  static constexpr std::size_t kMost = std::size_t{1} << 30;

  explicit RowBytes(std::size_t most = kMost) noexcept : most_(most) {}

  // Counts a process's `rows`; false, with nothing counted, when they pass the limit.
  [[nodiscard]] bool Add(std::span<const ModuleRow> rows) noexcept {
    std::size_t own = 0;
    for (const ModuleRow& row : rows) {
      own += sizeof(ModuleRow) +
             ((row.nt_path.size() + row.loader_path.size() + row.loader_detail.size()) *
              sizeof(wchar_t));
    }
    if (own > most_ - bytes_) {
      return false;
    }
    bytes_ += own;
    return true;
  }

 private:
  std::size_t most_;
  std::size_t bytes_ = 0;
};

}  // namespace qi::snapshot::detail
