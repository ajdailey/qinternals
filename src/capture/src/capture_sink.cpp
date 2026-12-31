#include "qi/capture/capture_sink.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {

CaptureSink::CaptureSink(std::vector<std::unique_ptr<Decoder>> decoders, etw::LayoutLookup lookup,
                         std::shared_ptr<RecordChannel> channel, std::function<void()> first,
                         std::shared_ptr<HeaderProcesses> headers)
    : decoders_(std::move(decoders)),
      schemas_(std::move(lookup)),
      channel_(std::move(channel)),
      first_(std::move(first)),
      headers_(std::move(headers)) {}

void CaptureSink::OnEvent(const native::EtwEvent& event) noexcept {
  try {
    if (first_) {
      std::exchange(first_, nullptr)();
    }
    const auto decoder = std::ranges::find_if(
        decoders_,
        [&event](const std::unique_ptr<Decoder>& d) { return d->Reads(event.provider); });
    if (decoder == decoders_.end()) {
      return;
    }
    Result<std::optional<Draft>> decoded = (*decoder)->Decode(event, schemas_);
    if (!decoded) {
      channel_->CountDecodeFailure(decoded.error());
      return;
    }
    if (!*decoded) {
      return;
    }
    Draft& draft = **decoded;
    if (headers_) {
      headers_->Count(event, draft.record);
    }
    SetStack(event, draft);
    channel_->Push(draft);
  } catch (...) {
    channel_->CountDecoderThrew();
  }
}

void CaptureSink::SetStack(const native::EtwEvent& event, Draft& draft) {
  // The stacks no row uses would take the operations' share of the channel.
  const bool keep =
      MakesRow(draft.record.operation) || draft.record.operation == Operation::kUserStack;
  const std::span<const std::uint64_t> stack =
      keep ? event.stack : std::span<const std::uint64_t>();
  std::span<const std::byte>& part = draft.parts.at(PartIndex(Part::kStack));
  if (event.stack_match == 0) {
    part = std::as_bytes(stack);
    return;
  }
  // The id stays without the stack too: the user part that follows then ends with this record.
  const std::span<std::uint64_t> words =
      std::span(matched_).first(1 + std::min(stack.size(), native::kMaxEtwStackFrames));
  words.front() = event.stack_match;
  std::ranges::copy(stack.first(words.size() - 1), words.subspan(1).begin());
  part = std::as_bytes(words);
  draft.record.flags = static_cast<std::uint8_t>(draft.record.flags | record_flag::kStackMatch);
}

}  // namespace qi::capture
