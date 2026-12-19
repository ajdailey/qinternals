#pragma once

#include <cstdint>
#include <string>

namespace qi::enrich {

// What a name lookup of an address gave.
enum class NameOutcome : std::uint8_t {
  kNamed,        // `name` holds the host name.
  kNoName,       // The resolver answered with no name, or failed.
  kAbandoned,    // No answer within the wait bound: show the address. A later answer is kept.
  kNotLookedUp,  // An unspecified or loopback address, never looked up.
};

struct AddressName {
  NameOutcome outcome = NameOutcome::kNoName;
  std::wstring name{};

  friend bool operator==(const AddressName&, const AddressName&) = default;
};

}  // namespace qi::enrich
