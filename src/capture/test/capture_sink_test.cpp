// CaptureSink: a decoded event reaches the channel with its stack; a refused event is counted
// decode failed; a decoder that throws is counted and the next event still decodes; an event of
// no decoder's provider is ignored.

#include "qi/capture/capture_sink.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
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

// Decodes id 0 to a record, refuses id 1, throws on id 2.
class ScriptedDecoder final : public Decoder {
 public:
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
    draft.record.operation = Operation::kFileRead;
    return draft;
  }
};

[[nodiscard]] std::vector<std::unique_ptr<Decoder>> Scripted() {
  std::vector<std::unique_ptr<Decoder>> decoders;
  decoders.push_back(std::make_unique<ScriptedDecoder>());
  return decoders;
}

TEST(CaptureSinkTest, EventsReachTheChannelWithTheirStacksAndFailuresAreCounted) {
  auto channel = std::make_shared<RecordChannel>(kManifestChannelLimits);
  CaptureSink sink(Scripted(), test::LookupOf(std::nullopt), channel);
  constexpr std::array<std::uint64_t, 3> kFrames{0x7FF6'0000'1000, 0x7FF6'0000'2000,
                                                 0x7FF6'0000'3000};
  const std::span<const std::byte> frames = std::as_bytes(std::span(kFrames));
  native::EtwEvent event;
  event.provider = kMockProvider;
  event.pid = test::kMockPid;
  event.stack = frames;
  event.stack_frame_bytes = sizeof(std::uint64_t);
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
  event.stack_frame_bytes = 0;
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
  EXPECT_EQ(popped.at(0).first.stack_frame_bytes, sizeof(std::uint64_t));
  EXPECT_EQ(popped.at(0).second, std::vector<std::byte>(frames.begin(), frames.end()));
  EXPECT_EQ(popped.at(1).first.stack_frame_bytes, 0U);
  EXPECT_TRUE(popped.at(1).second.empty());
}

}  // namespace
}  // namespace qi::capture
