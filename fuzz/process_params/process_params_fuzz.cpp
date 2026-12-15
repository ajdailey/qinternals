// RTL_USER_PROCESS_PARAMETERS reader (ReadProcessParametersAt) over this process: the first byte
// picks the layout row (even: 64-bit, odd: WOW64), the rest is the parameters block, zero-padded
// to the structure where the harness copies it. Any input decodes or fails without a crash, and no
// string passes the 32,767 characters a UNICODE_STRING can hold. A Buffer pointer can name any
// address of this process: ReadProcessMemory fails on an unmapped page instead of faulting.

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/process_parameters.h"

namespace qi::native::fuzz {

std::vector<std::uint64_t> ParametersBlock(std::span<const std::byte> source,
                                           const layouts::ProcessParametersOffsets& offsets,
                                           layouts::ProcessWidth width) {
  const std::size_t pointer = layouts::PointerSize(width);
  const std::size_t unicode_string = 2 * pointer;  // Two lengths, padding, Buffer.
  const std::size_t structure = std::max({std::size_t{offsets.flags} + sizeof(std::uint32_t),
                                          std::size_t{offsets.current_directory} + unicode_string,
                                          std::size_t{offsets.image_path_name} + unicode_string,
                                          std::size_t{offsets.command_line} + unicode_string,
                                          std::size_t{offsets.environment} + pointer,
                                          std::size_t{offsets.environment_size} + pointer});
  const std::size_t bytes = std::max(source.size(), structure);
  std::vector<std::uint64_t> block((bytes + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t));
  std::ranges::copy(source, std::as_writable_bytes(std::span(block)).begin());
  return block;
}

int ProcessParamsOneInput(const std::uint8_t* data, std::size_t size) {
  constexpr std::uint32_t kBuild = 26300;
  constexpr std::size_t kMaxChars = 32767;
  const std::span<const std::uint8_t> input(data, size);
  if (input.empty()) {
    return 0;
  }
  const layouts::ProcessWidth width =
      (input.front() & 1U) != 0 ? layouts::ProcessWidth::kWow64 : layouts::ProcessWidth::k64;
  const auto* row = layouts::FindRow(layouts::ProcessParametersRows(), kBuild, width);
  if (row == nullptr) {
    std::abort();
  }
  const std::vector<std::uint64_t> block =
      ParametersBlock(std::as_bytes(input.subspan(1)), row->offsets, width);
  const Result<layouts::ProcessParameters> parameters = layouts::ReadProcessParametersAt(
      GetCurrentProcess(), std::bit_cast<std::uintptr_t>(block.data()), row->offsets, width);
  if (parameters && (parameters->current_directory.size() > kMaxChars ||
                     parameters->image_path_name.size() > kMaxChars ||
                     parameters->command_line.size() > kMaxChars)) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::native::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls ProcessParamsOneInput, since it
// links both native harnesses.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::native::fuzz::ProcessParamsOneInput(data, size);
}
#endif
