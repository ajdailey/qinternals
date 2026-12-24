#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <vector>

#include "qi/native/etw_calls.h"

namespace qi::etw {

// The built-in layout of a classic FileIo, Registry or Process event; nullopt for an event without
// one. Its fields are those of TDH's answer on 26300, except FileIo 0, FileIo 77 and Registry 24:
// those have the layout of the other events of their documented class, not compared with TDH.
// TdhGetEventInformation answers a classic event's first query from WMI, which can block for
// seconds on a loaded host.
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
