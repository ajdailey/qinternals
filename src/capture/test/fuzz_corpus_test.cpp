// The etw_payload seed corpus: each committed seed, one per Kernel-Network data event and one per
// Kernel-Disk transfer, replays
// through the fuzz harness and decodes to its expected event; the classic kernel seeds are
// generated here, replayed to their expected operation (the Image seed to its fields), and written
// to fuzz-seeds under the preset's build directory for the gate's fuzz run.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "etw_payload_input.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/kernel_disk.h"
#include "qi/etw/kernel_network.h"
#include "qi/native/etw_calls.h"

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
  const std::map<std::wstring, DiskEvent> transfers = {
      {L"disk_read_10.bin", {.direction = DiskDirection::kRead, .pid = 0, .size = 65536}},
      {L"disk_write_11.bin", {.direction = DiskDirection::kWrite, .pid = 0, .size = 4096}}};
  std::size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(QI_ETW_PAYLOAD_CORPUS)) {
    const std::vector<std::uint8_t> seed = ReadSeed(entry.path());
    const std::wstring name = entry.path().filename().wstring();
    ASSERT_FALSE(seed.empty()) << entry.path();
    EXPECT_EQ(fuzz::EtwPayloadOneInput(seed.data(), seed.size()), 0) << entry.path();
    const std::optional<fuzz::PayloadInput> input =
        fuzz::ReadPayloadInput(std::as_bytes(std::span(seed)));
    ASSERT_TRUE(input.has_value()) << entry.path();
    const fuzz::PayloadInput& read = *input;
    ++seeds;
    if (const auto transfer = transfers.find(name); transfer != transfers.end()) {
      EXPECT_EQ(read.source, fuzz::PayloadSource::kDisk) << entry.path();
      EXPECT_EQ(DecodeKernelDisk(fuzz::EventOf(read)).value_or(std::nullopt), transfer->second)
          << entry.path();
      continue;
    }
    const auto want = expected.find(name);
    ASSERT_NE(want, expected.end()) << entry.path();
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
  }
  EXPECT_EQ(seeds, expected.size() + transfers.size());
}

constexpr unsigned kByteBits = 8;
constexpr std::uint64_t kLowByte = 0xFF;

// A seed in the etw_payload input format (etw_payload_input.h). Fields take the source's names by
// position.
class SeedBuilder {
 public:
  SeedBuilder(std::uint16_t id, fuzz::PayloadSource source, bool no_schema = false)
      : id_(id), source_(source), no_schema_(no_schema) {}

  SeedBuilder& Pointer(std::uint64_t value) {
    return Field<native::etw_in_type::kPointer, sizeof(std::uint64_t)>(value);
  }
  SeedBuilder& U32(std::uint32_t value) {
    return Field<native::etw_in_type::kUInt32, sizeof(value)>(value);
  }
  // A one-byte field at a position whose name the event does not read.
  SeedBuilder& Skipped() { return Field<native::etw_in_type::kUInt8, 1>(0); }
  SeedBuilder& Utf16(std::u16string_view text) {
    fields_.push_back(native::etw_in_type::kUnicodeString);
    return Text(text);
  }
  SeedBuilder& Ansi(std::string_view text) {
    fields_.push_back(native::etw_in_type::kAnsiString);
    for (const char c : text) {
      payload_.push_back(static_cast<std::uint8_t>(c));
    }
    payload_.push_back(0);
    return *this;
  }
  // Payload bytes no field describes: a fixed-layout event.
  SeedBuilder& RawPointer(std::uint64_t value) {
    Little<sizeof(value)>(value);
    return *this;
  }
  SeedBuilder& RawU32(std::uint32_t value) {
    Little<sizeof(value)>(value);
    return *this;
  }
  SeedBuilder& Text(std::u16string_view text) {
    Unterminated(text);
    Little<sizeof(char16_t)>(0);
    return *this;
  }
  SeedBuilder& Unterminated(std::u16string_view text) {
    for (const char16_t c : text) {
      Little<sizeof(c)>(c);
    }
    return *this;
  }

  // Each field: its in-type, a length of 0, a count of 1, no length or count field.
  [[nodiscard]] std::vector<std::uint8_t> Bytes() const {
    constexpr unsigned kSourceShift = 1;
    constexpr unsigned kNoSchemaBit = 0x10;
    constexpr std::uint8_t kNoIndex = 0xFF;
    std::vector<std::uint8_t> bytes;
    const auto word = [&bytes](std::uint16_t value) {
      bytes.push_back(static_cast<std::uint8_t>(value & kLowByte));
      bytes.push_back(static_cast<std::uint8_t>(value >> kByteBits));
    };
    word(id_);
    bytes.push_back(static_cast<std::uint8_t>((static_cast<unsigned>(source_) << kSourceShift) |
                                              (no_schema_ ? kNoSchemaBit : 0U)));
    bytes.push_back(static_cast<std::uint8_t>(fields_.size()));
    for (const std::uint16_t in_type : fields_) {
      word(in_type);
      word(0);
      word(1);
      bytes.push_back(kNoIndex);
      bytes.push_back(kNoIndex);
    }
    bytes.insert(bytes.end(), payload_.begin(), payload_.end());
    return bytes;
  }

 private:
  template <std::uint16_t InType, std::size_t Bytes>
  SeedBuilder& Field(std::uint64_t value) {
    fields_.push_back(InType);
    Little<Bytes>(value);
    return *this;
  }
  template <std::size_t Bytes>
  void Little(std::uint64_t value) {
    for (std::size_t i = 0; i < Bytes; ++i) {
      payload_.push_back(static_cast<std::uint8_t>((value >> (kByteBits * i)) & kLowByte));
    }
  }

  std::uint16_t id_;
  fuzz::PayloadSource source_;
  bool no_schema_;
  std::vector<std::uint16_t> fields_;  // In-types.
  std::vector<std::uint8_t> payload_;
};

struct ClassicSeed {
  std::wstring name;
  std::vector<std::uint8_t> bytes;
  capture::Operation operation;
};

// One seed per classic event shape the kernel decoder reads.
[[nodiscard]] std::vector<ClassicSeed> ClassicSeeds() {
  using capture::Operation;
  using fuzz::PayloadSource;
  constexpr std::uint64_t kObject = 0xFFFFA00000000020;
  constexpr std::uint64_t kKey = 0xFFFFA00000000030;
  constexpr std::uint32_t kThread = 88;
  constexpr std::uint32_t kCreateOptions = 0x60;
  constexpr std::uint32_t kAttributes = 0x20;
  constexpr std::uint32_t kShareAccess = 3;
  constexpr std::uint16_t kReadOpcode = 67;
  constexpr std::uint64_t kViewBase = 0x7FFE0000;
  constexpr std::uint64_t kViewSize = 0x10000;
  constexpr std::uint64_t kByteOffset = 0x2000;
  constexpr std::uint32_t kSystemPid = 4;
  constexpr std::uint64_t kKcb = 0xFFFFC00000000050;
  constexpr std::uint64_t kProcessKey = 0xFFFFD00000000000;
  constexpr std::uint32_t kChildPid = 5000;
  constexpr std::uint32_t kParentPid = 4000;
  std::vector<ClassicSeed> seeds;
  seeds.push_back({.name = L"classic_fileio_create_64.bin",
                   .bytes = SeedBuilder(file_io::kCreate, PayloadSource::kKernelFile)
                                .Pointer(kObject)
                                .Skipped()
                                .Pointer(kKey)
                                .Pointer(1)
                                .U32(kThread)
                                .U32(kCreateOptions)
                                .U32(kAttributes)
                                .U32(kShareAccess)
                                .Utf16(u"\\Device\\HarddiskVolume9\\mock\\c.txt")
                                .Bytes(),
                   .operation = Operation::kKernelFileCreate});
  seeds.push_back({.name = L"classic_fileio_read_67.bin",
                   .bytes = SeedBuilder(kReadOpcode, PayloadSource::kKernelFile)
                                .Pointer(kObject)
                                .Skipped()
                                .Pointer(kKey)
                                .Pointer(1)
                                .U32(kThread)
                                .Bytes(),
                   .operation = Operation::kKernelFileOperation});
  seeds.push_back({.name = L"classic_fileio_name_0.bin",
                   .bytes = SeedBuilder(file_io::kName, PayloadSource::kKernelFile)
                                .Pointer(kObject)
                                .Utf16(u"\\Device\\HarddiskVolume9\\mock\\v.dat")
                                .Bytes(),
                   .operation = Operation::kKernelFileName});
  seeds.push_back({.name = L"classic_fileio_rundown_36_no_schema.bin",
                   .bytes = SeedBuilder(file_io::kFileRundown, PayloadSource::kKernelFile, true)
                                .RawPointer(kKey)
                                .Text(u"\\Device\\HarddiskVolume9\\mock\\v.dat")
                                .Bytes(),
                   .operation = Operation::kKernelFileName});
  seeds.push_back({.name = L"classic_fileio_rundown_36_no_terminator.bin",
                   .bytes = SeedBuilder(file_io::kFileRundown, PayloadSource::kKernelFile, true)
                                .RawPointer(kKey)
                                .Unterminated(u"\\Device\\HarddiskVolume9\\mock\\v.dat")
                                .Bytes(),
                   .operation = Operation::kKernelFileName});
  seeds.push_back({.name = L"classic_fileio_mapfile_37.bin",
                   .bytes = SeedBuilder(file_io::kMapFile, PayloadSource::kKernelFile, true)
                                .RawPointer(kViewBase)
                                .RawPointer(kKey)
                                .RawPointer(0)
                                .RawPointer(kViewSize)
                                .RawPointer(kByteOffset)
                                .RawU32(kSystemPid)
                                .Bytes(),
                   .operation = Operation::kMapFile});
  seeds.push_back({.name = L"classic_registry_kcb_22.bin",
                   .bytes = SeedBuilder(registry_op::kKcbCreate, PayloadSource::kKernelRegistry)
                                .Pointer(kKcb)
                                .U32(0)
                                .Utf16(u"\\REGISTRY\\MACHINE\\MOCK")
                                .Bytes(),
                   .operation = Operation::kKcbName});
  seeds.push_back({.name = L"classic_process_start_1.bin",
                   .bytes = SeedBuilder(process_op::kStart, PayloadSource::kKernelProcess)
                                .Pointer(kProcessKey)
                                .U32(kChildPid)
                                .U32(kParentPid)
                                .U32(0)
                                .Ansi("mock.exe")
                                .Utf16(u"mock.exe --flagword")
                                .Bytes(),
                   .operation = Operation::kKernelProcessStart});
  return seeds;
}

// Writes a generated seed for the gate's fuzz run.
void WriteSeed(const std::wstring& name, const std::vector<std::uint8_t>& bytes) {
  const std::filesystem::path out(QI_ETW_PAYLOAD_GENERATED);
  std::error_code error;
  std::filesystem::create_directories(out, error);
  ASSERT_FALSE(error) << out;
  std::ofstream file(out / name, std::ios::binary | std::ios::trunc);
  for (const std::uint8_t byte : bytes) {
    file.put(static_cast<char>(byte));
  }
  EXPECT_TRUE(file.good()) << out / name;
}

TEST(FuzzCorpusTest, TheClassicSeedsDecodeToTheirOperationsAndAreWritten) {
  for (const ClassicSeed& seed : ClassicSeeds()) {
    EXPECT_EQ(fuzz::EtwPayloadOneInput(seed.bytes.data(), seed.bytes.size()), 0);
    const std::optional<fuzz::PayloadInput> input =
        fuzz::ReadPayloadInput(std::as_bytes(std::span(seed.bytes)));
    ASSERT_TRUE(input.has_value());
    const Result<std::optional<capture::Draft>> decoded = fuzz::DecodeInput(*input);
    ASSERT_TRUE(decoded.has_value()) << decoded.error().ToString();
    EXPECT_EQ(decoded->value_or(capture::Draft{}).record.operation, seed.operation);
    WriteSeed(seed.name, seed.bytes);
  }
}

TEST(FuzzCorpusTest, TheImageSeedReadsAndIsWritten) {
  constexpr std::uint64_t kBase = 0x7FFE0000;
  constexpr std::uint64_t kSize = 0x10000;
  constexpr std::uint32_t kPid = 5000;
  constexpr std::u16string_view kName = u"\\Device\\HarddiskVolume9\\mock\\a.dll";
  const std::vector<std::uint8_t> bytes =
      SeedBuilder(image_op::kRundownStart, fuzz::PayloadSource::kKernelImage, true)
          .RawPointer(kBase)
          .RawPointer(kSize)
          .RawU32(kPid)
          .RawU32(0)
          .RawU32(0)
          .RawU32(0)
          .RawPointer(kBase)
          .RawPointer(0)
          .RawPointer(0)
          .Text(kName)
          .Bytes();
  EXPECT_EQ(fuzz::EtwPayloadOneInput(bytes.data(), bytes.size()), 0);
  const std::optional<fuzz::PayloadInput> input =
      fuzz::ReadPayloadInput(std::as_bytes(std::span(bytes)));
  ASSERT_TRUE(input.has_value());
  const fuzz::PayloadInput& read = *input;
  EXPECT_EQ(fuzz::EventOf(read).provider, kImageClass);
  const Result<ImageFields> image = ReadImage(read.payload, read.pointer_size);
  ASSERT_TRUE(image.has_value()) << image.error().ToString();
  EXPECT_EQ(image->base, kBase);
  EXPECT_EQ(image->size, kSize);
  EXPECT_EQ(image->pid, kPid);
  EXPECT_EQ(image->name.size(), kName.size() * sizeof(char16_t));
  const Result<std::optional<capture::Draft>> decoded = fuzz::DecodeInput(read);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().ToString();
  EXPECT_EQ(decoded->value_or(capture::Draft{}).record.operation,
            capture::Operation::kKernelImageRundown);
  WriteSeed(L"classic_image_rundown_3.bin", bytes);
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
