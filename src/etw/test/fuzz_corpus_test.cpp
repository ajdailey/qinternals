// The etw_payload seed corpus: each seed, one per Kernel-Network data event, replays through the
// fuzz harness and decodes to its expected event.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "etw_payload_input.h"
#include "qi/common/expected.h"
#include "qi/etw/kernel_network.h"

namespace qi::etw::fuzz {
int EtwPayloadOneInput(const std::uint8_t* data, std::size_t size);
}  // namespace qi::etw::fuzz

namespace qi::etw {
namespace {

[[nodiscard]] std::vector<std::uint8_t> ReadSeed(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  std::vector<std::uint8_t> bytes(chars.size());
  for (std::size_t i = 0; i < chars.size(); ++i) {
    bytes.at(i) = static_cast<std::uint8_t>(chars.at(i));
  }
  return bytes;
}

// What a seed decodes to: the fields that tell the eight events apart.
struct Expected {
  NetworkProtocol protocol;
  NetworkDirection direction;
  bool ipv6;
  std::uint32_t pid;
  std::uint32_t size;
  std::uint16_t local_port;
  std::uint16_t remote_port;
};

TEST(FuzzCorpusTest, ReplaysTheEtwPayloadCorpus) {
  using enum NetworkProtocol;
  constexpr NetworkDirection kSend = NetworkDirection::kSend;
  constexpr NetworkDirection kReceive = NetworkDirection::kReceive;
  const std::map<std::wstring, Expected> expected = {
      {L"tcp4_send_10.bin",
       {.protocol = kTcp,
        .direction = kSend,
        .ipv6 = false,
        .pid = 17764,
        .size = 65536,
        .local_port = 53654,
        .remote_port = 53653}},
      {L"tcp4_recv_11.bin",
       {.protocol = kTcp,
        .direction = kReceive,
        .ipv6 = false,
        .pid = 17764,
        .size = 0,
        .local_port = 53654,
        .remote_port = 53653}},
      {L"tcp6_send_26.bin",
       {.protocol = kTcp,
        .direction = kSend,
        .ipv6 = true,
        .pid = 18852,
        .size = 65536,
        .local_port = 53656,
        .remote_port = 53655}},
      {L"tcp6_recv_27.bin",
       {.protocol = kTcp,
        .direction = kReceive,
        .ipv6 = true,
        .pid = 18852,
        .size = 4096,
        .local_port = 53656,
        .remote_port = 53655}},
      {L"udp4_send_42.bin",
       {.protocol = kUdp,
        .direction = kSend,
        .ipv6 = false,
        .pid = 19868,
        .size = 1000,
        .local_port = 59117,
        .remote_port = 59116}},
      {L"udp4_recv_43.bin",
       {.protocol = kUdp,
        .direction = kReceive,
        .ipv6 = false,
        .pid = 19868,
        .size = 1000,
        .local_port = 59117,
        .remote_port = 59116}},
      {L"udp6_send_58.bin",
       {.protocol = kUdp,
        .direction = kSend,
        .ipv6 = true,
        .pid = 21308,
        .size = 1000,
        .local_port = 59119,
        .remote_port = 59118}},
      {L"udp6_recv_59.bin",
       {.protocol = kUdp,
        .direction = kReceive,
        .ipv6 = true,
        .pid = 21308,
        .size = 1000,
        .local_port = 59119,
        .remote_port = 59118}},
  };
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_ETW_PAYLOAD_CORPUS)) {
    const std::vector<std::uint8_t> seed = ReadSeed(entry.path());
    const std::wstring name = entry.path().filename().wstring();
    ASSERT_FALSE(seed.empty()) << entry.path();
    EXPECT_EQ(fuzz::EtwPayloadOneInput(seed.data(), seed.size()), 0) << entry.path();
    const auto want = expected.find(name);
    ASSERT_NE(want, expected.end()) << entry.path();
    const std::optional<fuzz::PayloadInput> input =
        fuzz::ReadPayloadInput(std::as_bytes(std::span(seed)));
    ASSERT_TRUE(input.has_value()) << entry.path();
    const fuzz::PayloadInput& read = *input;
    const Result<std::optional<NetworkEvent>> decoded =
        KernelNetworkDecoder::Decode(read.id, read.layout, read.payload, read.pointer_size);
    ASSERT_TRUE(decoded.has_value()) << entry.path() << ": " << decoded.error().ToString();
    ASSERT_TRUE(decoded->has_value()) << entry.path();
    const NetworkEvent& event = **decoded;
    EXPECT_EQ(event.protocol, want->second.protocol) << entry.path();
    EXPECT_EQ(event.direction, want->second.direction) << entry.path();
    EXPECT_EQ(event.ipv6, want->second.ipv6) << entry.path();
    EXPECT_EQ(event.pid, want->second.pid) << entry.path();
    EXPECT_EQ(event.size, want->second.size) << entry.path();
    EXPECT_EQ(event.local_port, want->second.local_port) << entry.path();
    EXPECT_EQ(event.remote_port, want->second.remote_port) << entry.path();
    ++seeds;
  }
  EXPECT_EQ(seeds, expected.size());
}

TEST(FuzzCorpusTest, AShortOrBrokenInputEndsCleanly) {
  const std::vector<std::uint8_t> header_only{10, 0, 0, 3};
  EXPECT_EQ(fuzz::EtwPayloadOneInput(header_only.data(), header_only.size()), 0);
  EXPECT_FALSE(fuzz::ReadPayloadInput(std::as_bytes(std::span(header_only))).has_value());
  const std::vector<std::uint8_t> empty;
  EXPECT_EQ(fuzz::EtwPayloadOneInput(empty.data(), empty.size()), 0);
}

}  // namespace
}  // namespace qi::etw
