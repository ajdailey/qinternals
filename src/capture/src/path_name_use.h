#pragma once

#include <cstddef>
#include <optional>
#include <string_view>

#include "qi/capture/capture_file.h"
#include "qi/capture/qic_writer.h"

namespace qi::capture::detail {

// Collects the entries of the PC's PathNames that the strings of a capture start with.
class PathNameUse {
 public:
  explicit PathNameUse(PathNameSource source);

  void See(std::wstring_view text);
  [[nodiscard]] const PathNames& used() const noexcept { return used_; }

 private:
  // The place in known_.drives of the longest device that covers `path`, the first of equals.
  [[nodiscard]] std::optional<std::size_t> DriveOf(std::wstring_view path) const;

  PathNameSource source_;
  PathNames known_;
  PathNames used_;
};

}  // namespace qi::capture::detail
