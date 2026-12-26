#pragma once

#include <cstdint>
#include <string_view>

#include "qi/capture/raw_record.h"

namespace qi::capture::detail {

// Whether another key object can be at the record's address from this record on.
[[nodiscard]] bool ChangesKey(const RawRecord& record) noexcept;
// The kernel session's opcode for a Kernel-Registry operation; 0 for a record that has none.
[[nodiscard]] std::uint8_t ClassicOpcode(Operation operation) noexcept;
// Whether `name` is a key in a Windows container's own part of the registry.
[[nodiscard]] bool IsContainerKey(std::wstring_view name);

}  // namespace qi::capture::detail
