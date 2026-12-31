// Loader walk over a buffer (BufferRemoteMemory): the first byte picks the layout row (even:
// 64-bit, odd: WOW64), the rest is memory at kBase with the PEB at its start. Any input ends the
// walk with a LoaderWalkEnd or a failed first read, without a crash or a read outside the input,
// and decodes at most kMaxLinks entries.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "layouts/layout_readers.h"
#include "layouts/layout_table.h"
#include "layouts/peb_loader.h"
#include "remote_memory.h"

namespace qi::native::fuzz {

int LoaderWalkOneInput(const std::uint8_t* data, std::size_t size) {
  constexpr std::uint64_t kBase = 0x10000;
  constexpr std::uint32_t kBuild = 26300;
  constexpr std::size_t kMaxLinks = 64;
  const std::span<const std::uint8_t> input(data, size);
  if (input.empty()) {
    return 0;
  }
  const layouts::ProcessWidth width =
      (input.front() & 1U) != 0 ? layouts::ProcessWidth::kWow64 : layouts::ProcessWidth::k64;
  const auto* row = layouts::FindRow(layouts::PebLoaderRows(), kBuild, width);
  if (row == nullptr) {
    std::abort();
  }
  const BufferRemoteMemory memory(kBase, std::as_bytes(input.subspan(1)));
  const Result<layouts::LoaderList> list =
      layouts::ReadLoaderList(memory, kBase, row->offsets, width, {.links = kMaxLinks});
  if (list && list->entries.size() > kMaxLinks) {
    std::abort();
  }
  return 0;
}

}  // namespace qi::native::fuzz

// The unit test compiles this file with QI_FUZZ_REPLAY and calls LoaderWalkOneInput, since it
// links both native harnesses.
#ifndef QI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  return qi::native::fuzz::LoaderWalkOneInput(data, size);
}
#endif
