#include "qi/etw/kernel_disk.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>

#include "qi/common/log_sink.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint16_t kReadId = 10;
constexpr std::uint16_t kWriteId = 11;
constexpr std::uint8_t kKnownVersion = 0;
// The two events carry no keyword of the provider's own.
constexpr std::uint64_t kEveryKeyword = ~std::uint64_t{0};
constexpr std::size_t kTransferSizeAt = 2 * sizeof(std::uint32_t);  // DiskNumber, IrpFlags.
constexpr unsigned kByteBits = 8;

[[nodiscard]] bool IsTransfer(std::uint16_t id) noexcept { return id == kReadId || id == kWriteId; }

[[nodiscard]] std::uint32_t LittleEndian(std::span<const std::byte> bytes) {
  std::uint32_t value = 0;
  unsigned shift = 0;
  for (const std::byte byte : bytes) {
    value |= static_cast<std::uint32_t>(byte) << shift;
    shift += kByteBits;
  }
  return value;
}

}  // namespace

SessionSpec KernelDiskSession() {
  return {.kind = L"disk",
          .mode = native::EtwLoggerMode::kRealTime,
          .providers = {{.id = kKernelDiskProvider,
                         .level = kTraceLevelVerbose,
                         .keywords = kEveryKeyword,
                         .stacks = false,
                         .rundown_keywords = 0}},
          .classic_flags = 0,
          .buffer_kib = 0,
          .minimum_buffers = 0,
          .maximum_buffers = 0,
          .flush_timer = std::chrono::seconds{0},
          .stacks = false};
}

std::optional<DiskEvent> KernelDiskDecoder::Read(const native::EtwEvent& event) {
  if (!IsTransfer(event.id) || event.version != kKnownVersion ||
      event.payload.size() < kTransferSizeAt + sizeof(std::uint32_t)) {
    return std::nullopt;
  }
  return DiskEvent{
      .direction = event.id == kReadId ? DiskDirection::kRead : DiskDirection::kWrite,
      .pid = event.pid,
      .size = LittleEndian(event.payload.subspan(kTransferSizeAt, sizeof(std::uint32_t)))};
}

std::optional<DiskEvent> KernelDiskDecoder::Decode(const native::EtwEvent& event) {
  if (event.provider != kKernelDiskProvider || !IsTransfer(event.id)) {
    return std::nullopt;
  }
  const std::optional<DiskEvent> transfer = Read(event);
  if (!transfer && !warned_.exchange(true)) {
    log_->Write(LogLevel::kWarn, L"etw",
                std::format(L"Kernel-Disk event {}, version {}, {} bytes, is not a layout this "
                            L"program reads: such transfers are not counted",
                            event.id, event.version, event.payload.size()));
  }
  return transfer;
}

}  // namespace qi::etw
