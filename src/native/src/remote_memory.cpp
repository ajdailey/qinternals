#include "remote_memory.h"

#include <algorithm>
#include <expected>
#include <format>

#include "process_memory.h"

namespace qi::native {

Result<void> ProcessRemoteMemory::Read(std::uint64_t address, std::span<std::byte> out) const {
  return ReadProcessBytes(process_, address, out, *calls_);
}

Result<void> BufferRemoteMemory::Read(std::uint64_t address, std::span<std::byte> out) const {
  if (address < base_ || address - base_ > bytes_.size() ||
      out.size() > bytes_.size() - (address - base_)) {
    return std::unexpected(Error::Win32(
        ERROR_PARTIAL_COPY, std::format(L"buffer read (0x{:X}, {} bytes)", address, out.size())));
  }
  std::ranges::copy(bytes_.subspan(static_cast<std::size_t>(address - base_), out.size()),
                    out.begin());
  return {};
}

Result<std::uint32_t> ReadUlong(const RemoteMemory& memory, std::uint64_t address) {
  std::uint32_t value = 0;
  Result<void> read = memory.Read(address, std::as_writable_bytes(std::span(&value, 1)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return value;
}

Result<std::uint64_t> ReadPointer(const RemoteMemory& memory, std::uint64_t address,
                                  layouts::ProcessWidth width) {
  if (width == layouts::ProcessWidth::kWow64) {
    return ReadUlong(memory, address);
  }
  std::uint64_t value = 0;
  Result<void> read = memory.Read(address, std::as_writable_bytes(std::span(&value, 1)));
  if (!read) {
    return std::unexpected(read.error());
  }
  return value;
}

}  // namespace qi::native
