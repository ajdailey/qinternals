#pragma once

#include <cstdint>
#include <span>

#include "layouts/layout_table.h"

namespace qi::native::layouts {

// Byte offsets of the loader fields read from a process: PEB, PEB_LDR_DATA,
// LDR_DATA_TABLE_ENTRY and LDR_DDAG_NODE. A loader list entry starts with its InLoadOrderLinks.
struct PebLoaderOffsets {
  std::uint32_t peb_image_base = 0;     // PEB.ImageBaseAddress
  std::uint32_t peb_ldr = 0;            // PEB.Ldr
  std::uint32_t ldr_in_load_order = 0;  // PEB_LDR_DATA.InLoadOrderModuleList
  std::uint32_t entry_dll_base = 0;     // LDR_DATA_TABLE_ENTRY.DllBase
  std::uint32_t entry_size_of_image = 0;
  std::uint32_t entry_full_name = 0;  // FullDllName, a UNICODE_STRING
  std::uint32_t entry_base_name = 0;  // BaseDllName, a UNICODE_STRING
  std::uint32_t entry_flags = 0;
  std::uint32_t entry_obsolete_load_count = 0;
  std::uint32_t entry_ddag_node = 0;
  std::uint32_t entry_node_module_link = 0;  // NodeModuleLink, in LDR_DDAG_NODE.Modules
  std::uint32_t entry_load_time = 0;         // LARGE_INTEGER
  std::uint32_t entry_load_reason = 0;
  std::uint32_t entry_size = 0;       // Bytes that hold every field above.
  std::uint32_t ddag_modules = 0;     // LDR_DDAG_NODE.Modules, a LIST_ENTRY
  std::uint32_t ddag_load_count = 0;  // LDR_DDAG_NODE.LoadCount
};

[[nodiscard]] std::span<const LayoutRow<PebLoaderOffsets>> PebLoaderRows() noexcept;

}  // namespace qi::native::layouts
