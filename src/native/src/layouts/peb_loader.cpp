#include "layouts/peb_loader.h"

#include <array>
#include <cstdint>

namespace qi::native::layouts {
namespace {

constexpr std::array<std::uint32_t, 4> kVerifiedX64 = {19045, 20348, 26100, 26300};

constexpr std::array kRows = {
    LayoutRow<PebLoaderOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.peb_image_base = 0x10,
                    .peb_ldr = 0x18,
                    .ldr_in_load_order = 0x10,
                    .entry_dll_base = 0x30,
                    .entry_size_of_image = 0x40,
                    .entry_full_name = 0x48,
                    .entry_base_name = 0x58,
                    .entry_flags = 0x68,
                    .entry_obsolete_load_count = 0x6C,
                    .entry_ddag_node = 0x98,
                    .entry_node_module_link = 0xA0,
                    .entry_load_time = 0x100,
                    .entry_load_reason = 0x10C,
                    .entry_size = 0x110,
                    .ddag_modules = 0x00,
                    .ddag_load_count = 0x18},
        .verified_x64 = kVerifiedX64,
        .verified_arm64 = {},
    },
    LayoutRow<PebLoaderOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::kWow64,
        .offsets = {.peb_image_base = 0x08,
                    .peb_ldr = 0x0C,
                    .ldr_in_load_order = 0x0C,
                    .entry_dll_base = 0x18,
                    .entry_size_of_image = 0x20,
                    .entry_full_name = 0x24,
                    .entry_base_name = 0x2C,
                    .entry_flags = 0x34,
                    .entry_obsolete_load_count = 0x38,
                    .entry_ddag_node = 0x50,
                    .entry_node_module_link = 0x54,
                    .entry_load_time = 0x88,
                    .entry_load_reason = 0x94,
                    .entry_size = 0x98,
                    .ddag_modules = 0x00,
                    .ddag_load_count = 0x0C},
        .verified_x64 = kVerifiedX64,
        .verified_arm64 = {},
    },
};

}  // namespace

std::span<const LayoutRow<PebLoaderOffsets>> PebLoaderRows() noexcept { return kRows; }

}  // namespace qi::native::layouts
