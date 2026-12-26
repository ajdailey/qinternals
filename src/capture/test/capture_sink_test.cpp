// CaptureSink: a decoded event reaches the channel with its stack; a refused event is counted
// decode failed; a decoder that throws is counted and the next event still decodes; an event of
// no decoder's provider is ignored; a record that makes no row keeps no stack.

#include "qi/capture/capture_sink.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"
#include "synthetic_events.h"

namespace qi::capture {
namespace {

constexpr native::Guid kMockProvider{.data1 = 0x12345678, .data2 = 1, .data3 = 2, .data4 = {}};
constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::uint16_t kRefused = 1;
constexpr std::uint16_t kThrows = 2;

// Decodes id 0 to a record of `operation`, refuses id 1, throws on id 2.
class ScriptedDecoder final : public Decoder {
 public:
  explicit ScriptedDecoder(Operation operation) : operation_(operation) {}

  [[nodiscard]] bool Reads(const native::Guid& provider) const override {
    return provider == kMockProvider;
  }
  [[nodiscard]] Result<std::optional<Draft>> Decode(const native::EtwEvent& event,
                                                    etw::SchemaCache& /*schemas*/) const override {
    if (event.id == kRefused) {
      return std::unexpected(Error::Win32(kErrorInvalidData, L"mock refusal"));
    }
    if (event.id == kThrows) {
      throw std::runtime_error("mock decoder failure");
    }
    Draft draft;
    draft.record.pid = event.pid;
    draft.record.operation = operation_;
    return draft;
  }

 private:
  Operation operation_;
};

[[nodiscard]] std::vector<std::unique_ptr<Decoder>> Scripted(
    Operation operation = Operation::kFileRead) {
  std::vector<std::unique_ptr<Decoder>> decoders;
  decoders.push_back(std::make_unique<ScriptedDecoder>(operation));
  return decoders;
}

TEST(CaptureSinkTest, EventsReachTheChannelWithTheirStacksAndFailuresAreCounted) {
  auto channel = std::make_shared<RecordChannel>(kManifestChannelLimits);
  CaptureSink sink(Scripted(), test::LookupOf(std::nullopt), channel);
  constexpr std::array<std::uint64_t, 3> kFrames{0x7FF6'0000'1000, 0x7FF6'0000'2000,
                                                 0x7FF6'0000'3000};
  native::EtwEvent event;
  event.provider = kMockProvider;
  event.pid = test::kMockPid;
  event.stack = kFrames;
  sink.OnEvent(event);
  native::EtwEvent refused = event;
  refused.id = kRefused;
  sink.OnEvent(refused);
  native::EtwEvent throws = event;
  throws.id = kThrows;
  sink.OnEvent(throws);
  native::EtwEvent other = event;
  other.provider = native::Guid{};
  sink.OnEvent(other);
  event.stack = {};
  sink.OnEvent(event);

  const LossCounts losses = channel->Losses();
  EXPECT_EQ(losses.decode_failed, 1U);
  EXPECT_EQ(losses.decoder_threw, 1U);
  std::vector<std::pair<RawRecord, std::vector<std::byte>>> popped;
  while (channel->TryPop([&popped](const RawRecord& record, const PartReader& parts) {
    popped.emplace_back(record, parts.Bytes(Part::kStack));
  })) {
  }
  ASSERT_EQ(popped.size(), 2U);
  EXPECT_EQ(popped.at(0).first.pid, test::kMockPid);
  const std::span<const std::byte> frames = std::as_bytes(std::span(kFrames));
  EXPECT_EQ(popped.at(0).second, std::vector<std::byte>(frames.begin(), frames.end()));
  EXPECT_TRUE(popped.at(1).second.empty());
}

TEST(CaptureSinkTest, AnEventLoggedByAnotherProcessIsKeptAndCounted) {
  auto channel = std::make_shared<RecordChannel>(kManifestChannelLimits);
  auto headers = std::make_shared<HeaderProcesses>();
  // The scripted record's parent is 0.
  CaptureSink sink(Scripted(Operation::kProcessStart), test::LookupOf(std::nullopt), channel, {},
                   headers);
  native::EtwEvent event;
  event.provider = kMockProvider;
  event.pid = test::kMockPid;
  sink.OnEvent(event);
  EXPECT_EQ(headers->Text(), L"process start 0/0/1");
  EXPECT_TRUE(channel->TryPop([](const RawRecord& /*record*/, const PartReader& /*parts*/) {}));
}

TEST(CaptureSinkTest, OnlyARecordThatMakesARowKeepsItsStack) {
  constexpr std::array<std::uint64_t, 1> kFrame{0x7FF6'0000'1000};
  native::EtwEvent event;
  event.provider = kMockProvider;
  event.stack = kFrame;
  const auto kept = [&event](Operation operation) {
    const auto channel = std::make_shared<RecordChannel>(kManifestChannelLimits);
    CaptureSink(Scripted(operation), test::LookupOf(std::nullopt), channel).OnEvent(event);
    std::size_t bytes = 0;
    EXPECT_TRUE(channel->TryPop([&bytes](const RawRecord& /*record*/, const PartReader& parts) {
      bytes = parts.Size(Part::kStack);
    }));
    return bytes != 0;
  };
  for (const Operation operation :
       {Operation::kFileOperationEnd, Operation::kFileName, Operation::kFileNameDelete,
        Operation::kFileDeletePath, Operation::kFileRenamePath, Operation::kFileSetLinkPath,
        Operation::kRegKeyName}) {
    EXPECT_FALSE(kept(operation)) << static_cast<int>(operation);
  }
  for (const Operation operation : {Operation::kFileCreate, Operation::kFileRename,
                                    Operation::kRegOpenKey, Operation::kProcessStart}) {
    EXPECT_TRUE(kept(operation)) << static_cast<int>(operation);
  }
}

// The channel has the match id in front of the addresses; a completion keeps the id alone, so that
// the user part that follows it ends with it.
TEST(CaptureSinkTest, AStackInTwoPartsKeepsItsMatchId) {
  constexpr std::uint64_t kMatch = 0x2B242BA;
  constexpr std::array<std::uint64_t, 2> kFrames{0x7FF6'0000'1000, 0x7FF6'0000'2000};
  native::EtwEvent event;
  event.provider = kMockProvider;
  event.stack = kFrames;
  event.stack_match = kMatch;
  const auto words = [&event](Operation operation) {
    const auto channel = std::make_shared<RecordChannel>(kManifestChannelLimits);
    CaptureSink(Scripted(operation), test::LookupOf(std::nullopt), channel).OnEvent(event);
    std::vector<std::uint64_t> read;
    EXPECT_TRUE(channel->TryPop([&read](const RawRecord& record, const PartReader& parts) {
      EXPECT_NE(record.flags & record_flag::kStackMatch, 0);
      read.resize(parts.Size(Part::kStack) / sizeof(std::uint64_t));
      parts.CopyTo(Part::kStack, std::as_writable_bytes(std::span(read)));
    }));
    return read;
  };
  const std::vector<std::uint64_t> whole{kMatch, kFrames.at(0), kFrames.at(1)};
  EXPECT_EQ(words(Operation::kFileRead), whole);
  EXPECT_EQ(words(Operation::kUserStack), whole);
  EXPECT_EQ(words(Operation::kFileOperationEnd), std::vector<std::uint64_t>{kMatch});
}

}  // namespace
}  // namespace qi::capture
