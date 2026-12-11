#pragma once

#include <cstdint>
#include <span>

#include "layouts/layout_table.h"

namespace qi::native::layouts {

// Byte offsets of PEB.ProcessParameters and the RTL_USER_PROCESS_PARAMETERS fields read from a
// process.
struct ProcessParametersOffsets {
  std::uint32_t peb_process_parameters = 0;  // PEB.ProcessParameters
  std::uint32_t flags = 0;                   // RTL_USER_PROC_PARAMS_NORMALIZED is bit 0
  std::uint32_t current_directory = 0;       // CurrentDirectory.DosPath, a UNICODE_STRING
  std::uint32_t image_path_name = 0;         // UNICODE_STRING
  std::uint32_t command_line = 0;            // UNICODE_STRING
  std::uint32_t environment = 0;             // Pointer to the environment block
  std::uint32_t environment_size = 0;        // ULONG_PTR, in bytes
};

[[nodiscard]] std::span<const LayoutRow<ProcessParametersOffsets>> ProcessParametersRows() noexcept;

}  // namespace qi::native::layouts
