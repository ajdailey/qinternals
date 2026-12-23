#include "qi/capture/capture_sink.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/expected.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {
namespace {

// Whether a record's stack is a row's. The merge reads no stack of a completion, a path or a name:
// about half of the file events, whose stacks would take the operations' share of the channel.
[[nodiscard]] bool MakesRow(Operation operation) noexcept {
  switch (operation) {
    case Operation::kFileName:
    case Operation::kFileNameDelete:
    case Operation::kFileOperationEnd:
    case Operation::kFileDeletePath:
    case Operation::kFileRenamePath:
    case Operation::kFileSetLinkPath:
    case Operation::kRegKeyName:
      return false;
    default:
      return true;
  }
}

}  // namespace

CaptureSink::CaptureSink(std::vector<std::unique_ptr<Decoder>> decoders, etw::LayoutLookup lookup,
                         std::shared_ptr<RecordChannel> channel, std::function<void()> first)
    : decoders_(std::move(decoders)),
      schemas_(std::move(lookup)),
      channel_(std::move(channel)),
      first_(std::move(first)) {}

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
    if (!event.stack.empty() && MakesRow(draft.record.operation)) {
      draft.parts.at(PartIndex(Part::kStack)) = event.stack;
      draft.record.stack_frame_bytes = static_cast<std::uint8_t>(event.stack_frame_bytes);
    }
    channel_->Push(draft);
  } catch (...) {
    channel_->CountDecoderThrew();
  }
}

}  // namespace qi::capture
