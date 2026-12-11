#include "layouts/process_parameters.h"

#include <array>
#include <cstdint>

namespace qi::native::layouts {
namespace {

constexpr std::array<std::uint32_t, 4> kVerifiedX64 = {19045, 20348, 26100, 26300};

constexpr std::array kRows = {
    LayoutRow<ProcessParametersOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::k64,
        .offsets = {.peb_process_parameters = 0x20,
                    .flags = 0x08,
                    .current_directory = 0x38,
                    .image_path_name = 0x60,
                    .command_line = 0x70,
                    .environment = 0x80,
                    .environment_size = 0x3F0},
        .verified_x64 = kVerifiedX64,
        .verified_arm64 = {},
    },
    LayoutRow<ProcessParametersOffsets>{
        .builds = {.first = 19041, .last = kOpenEnded},
        .width = ProcessWidth::kWow64,
        .offsets = {.peb_process_parameters = 0x10,
                    .flags = 0x08,
                    .current_directory = 0x24,
                    .image_path_name = 0x38,
                    .command_line = 0x40,
                    .environment = 0x48,
                    .environment_size = 0x290},
        .verified_x64 = kVerifiedX64,
        .verified_arm64 = {},
    },
};

}  // namespace

std::span<const LayoutRow<ProcessParametersOffsets>> ProcessParametersRows() noexcept {
  return kRows;
}

}  // namespace qi::native::layouts
