#pragma once

#include <cstdint>
#include <string>

namespace qi::native {

// Where a name came from.
enum class SymbolSource : std::uint8_t {
  kPdb,
  kExports,  // The image's export table: the nearest export below the address, or its neighbor.
  kOther,
};

struct FoundSymbol {
  std::wstring name{};       // Undecorated.
  std::uint64_t offset = 0;  // From the symbol's start to the address.
  SymbolSource source = SymbolSource::kOther;
  std::wstring pdb{};  // The PDB read; empty when there is none.

  friend bool operator==(const FoundSymbol&, const FoundSymbol&) = default;
};

}  // namespace qi::native
