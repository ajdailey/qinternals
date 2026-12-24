#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <vector>

#include "qi/native/etw_calls.h"

namespace qi::etw {

// The built-in layout of a classic FileIo, Registry or Process event, equal to TDH's; nullopt for
// an event without one. TdhGetEventInformation answers a classic event's first query from WMI,
// which can block for seconds on a loaded host.
[[nodiscard]] std::optional<native::EtwLayout> ClassicLayout(const native::EtwEvent& event);

// One event kind ClassicLayout has.
struct ClassicLayoutKey {
  native::Guid provider{};
  std::uint8_t version = 0;
  std::uint8_t opcode = 0;

  friend auto operator<=>(const ClassicLayoutKey&, const ClassicLayoutKey&) = default;
};

// Every kind, in no order.
[[nodiscard]] std::vector<ClassicLayoutKey> ClassicLayoutKeys();

}  // namespace qi::etw
