// DecodeKernelDisk over built payloads: a read's and a write's bytes for the event header's PID,
// with 8-byte and 4-byte pointers after them; another version and a payload that ends before
// TransferSize's end are errors; other events count nothing.

#include "qi/etw/kernel_disk.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint16_t kReadId = 10;
constexpr std::uint16_t kWriteId = 11;
constexpr std::uint16_t kFlushId = 14;
constexpr std::uint32_t kPid = 4242;
constexpr std::uint32_t kSize = 0x00012000;  // Every byte order but the right one reads another.
constexpr std::size_t kPayloadBytes = 48;
constexpr std::size_t kPayloadBytes32 = 40;
constexpr std::size_t kTransferSizeEnd = 12;

// A payload of version 0: TransferSize at offset 8, every other byte 0xEE.
[[nodiscard]] std::vector<std::byte> Payload(std::size_t bytes) {
  constexpr std::byte kFiller{0xEE};
  constexpr std::size_t kSizeAt = 8;
  constexpr unsigned kByteBits = 8;
  std::vector<std::byte> payload(kPayloadBytes, kFiller);
  for (std::size_t i = 0; i < sizeof(kSize); ++i) {
    payload.at(kSizeAt + i) = static_cast<std::byte>(kSize >> (kByteBits * i));
  }
  payload.resize(bytes);
  return payload;
}

[[nodiscard]] native::EtwEvent Event(std::uint16_t id, std::span<const std::byte> payload) {
  native::EtwEvent event;
  event.provider = kKernelDiskProvider;
  event.id = id;
  event.pid = kPid;
  event.payload = payload;
  return event;
}

TEST(KernelDiskTest, AReadAndAWriteCountTheirTransferSizeForTheHeadersPid) {
  for (const std::size_t bytes : {kPayloadBytes, kPayloadBytes32, kTransferSizeEnd}) {
    const std::vector<std::byte> payload = Payload(bytes);
    EXPECT_EQ(DecodeKernelDisk(Event(kReadId, payload)).value_or(std::nullopt),
              (DiskEvent{.direction = DiskDirection::kRead, .pid = kPid, .size = kSize}));
    EXPECT_EQ(DecodeKernelDisk(Event(kWriteId, payload)).value_or(std::nullopt),
              (DiskEvent{.direction = DiskDirection::kWrite, .pid = kPid, .size = kSize}));
  }
}

TEST(KernelDiskTest, AnotherVersionOrAShortPayloadIsAnError) {
  constexpr std::uint32_t kErrorInvalidData = 13;
  const std::vector<std::byte> payload = Payload(kPayloadBytes);
  native::EtwEvent newer = Event(kReadId, payload);
  newer.version = 1;
  const Result<std::optional<DiskEvent>> unknown = DecodeKernelDisk(newer);
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code(), kErrorInvalidData);
  EXPECT_TRUE(unknown.error().ToString().contains(
      L"on this Windows build, Kernel-Disk event 10, version 1, 48 bytes"))
      << unknown.error().ToString();
  const std::vector<std::byte> cut = Payload(kTransferSizeEnd - 1);
  EXPECT_FALSE(DecodeKernelDisk(Event(kWriteId, cut)).has_value());
  EXPECT_FALSE(DecodeKernelDisk(Event(kReadId, {})).has_value());
}

TEST(KernelDiskTest, OtherEventsCountNothing) {
  const std::vector<std::byte> payload = Payload(kPayloadBytes);
  native::EtwEvent network = Event(kReadId, payload);
  network.provider = kKernelNetworkProvider;
  native::EtwEvent flush = Event(kFlushId, {});
  flush.version = 1;
  for (const native::EtwEvent& event : {network, flush}) {
    const Result<std::optional<DiskEvent>> decoded = DecodeKernelDisk(event);
    ASSERT_TRUE(decoded.has_value()) << event.id;
    EXPECT_EQ(*decoded, std::nullopt) << event.id;
  }
}

TEST(KernelDiskTest, TheSessionIsOneProviderOfItsOwnKind) {
  const SessionSpec spec = KernelDiskSession();
  EXPECT_EQ(spec.kind, L"disk");
  EXPECT_EQ(spec.mode, native::EtwLoggerMode::kRealTime);
  ASSERT_EQ(spec.providers.size(), 1U);
  EXPECT_EQ(spec.providers.front().id, kKernelDiskProvider);
  EXPECT_EQ(spec.providers.front().level, kTraceLevelVerbose);
}

}  // namespace
}  // namespace qi::etw
