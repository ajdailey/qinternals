#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "qi/pe/pe_image.h"

namespace qi::pe {

// Signs of a packer: a program that stores an image compressed or encrypted and unpacks it in
// memory when it runs. The rules are QInternals' own. A match is a sign and no proof, and an image
// without one can still be packed. The last two rules pass over a discardable section: drivers have
// writable ones with the entry point (INIT), and the kernel an empty one.
enum class PackedRule : std::uint8_t {
  kSectionName,         // A section has a name a known packer gives its sections.
  kWritableEntryPoint,  // The entry point is in a section that is writable and executable.
  // An executable section has no bytes in the file and some in memory. Not .textbss, which the
  // linker writes with /INCREMENTAL.
  kEmptyExecutableSection,
};

struct PackedMatch {
  PackedRule rule = PackedRule::kSectionName;
  std::size_t section = 0;  // The index of the section that matched.

  friend bool operator==(const PackedMatch&, const PackedMatch&) = default;
};

// The first rule that matches, in the order of PackedRule, with the first section it matches;
// nullopt when none does.
[[nodiscard]] std::optional<PackedMatch> FindPackedSign(const ImageHeaders& headers);

}  // namespace qi::pe
