#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "layouts/layout_table.h"
#include "qi/common/expected.h"
#include "qi/native/system_calls.h"

namespace qi::native {

// The memory of a process the loader walk reads. Every value read is untrusted: another process's
// memory can change or be freed between two reads, and a buffer can hold anything.
class RemoteMemory {
 public:
  RemoteMemory() = default;
  RemoteMemory(const RemoteMemory&) = delete;
  RemoteMemory& operator=(const RemoteMemory&) = delete;
  RemoteMemory(RemoteMemory&&) = delete;
  RemoteMemory& operator=(RemoteMemory&&) = delete;
  virtual ~RemoteMemory() = default;

  // Copies out.size() bytes at `address`; fails unless every byte is read.
  [[nodiscard]] virtual Result<void> Read(std::uint64_t address,
                                          std::span<std::byte> out) const = 0;
};

// ReadProcessMemory on a process opened with PROCESS_VM_READ (ReadProcessBytes), through `calls`,
// which outlives it.
class ProcessRemoteMemory final : public RemoteMemory {
 public:
  ProcessRemoteMemory(HANDLE process, const SystemCalls& calls) noexcept
      : process_(process), calls_(&calls) {}
  ProcessRemoteMemory(HANDLE process, const SystemCalls&& calls) = delete;
  [[nodiscard]] Result<void> Read(std::uint64_t address, std::span<std::byte> out) const override;

 private:
  HANDLE process_;
  const SystemCalls* calls_;
};

// `bytes` at addresses `base` to base + bytes.size(), for tests and fuzz targets. A read outside
// them fails with ERROR_PARTIAL_COPY, as ReadProcessMemory does for an unmapped page.
class BufferRemoteMemory final : public RemoteMemory {
 public:
  BufferRemoteMemory(std::uint64_t base, std::span<const std::byte> bytes) noexcept
      : base_(base), bytes_(bytes) {}
  [[nodiscard]] Result<void> Read(std::uint64_t address, std::span<std::byte> out) const override;

 private:
  std::uint64_t base_;
  std::span<const std::byte> bytes_;
};

[[nodiscard]] Result<std::uint32_t> ReadUlong(const RemoteMemory& memory, std::uint64_t address);

// A pointer at `address`: 8 bytes for a 64-bit layout, 4 bytes zero-extended for WOW64.
[[nodiscard]] Result<std::uint64_t> ReadPointer(const RemoteMemory& memory, std::uint64_t address,
                                                layouts::ProcessWidth width);

}  // namespace qi::native
