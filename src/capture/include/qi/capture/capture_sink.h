#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/header_processes.h"
#include "qi/capture/record_channel.h"
#include "qi/etw/schema_cache.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {

// One session's consumer callback: each event goes to the decoder that reads its provider, and
// its draft into the channel, with the event's stack when the operation makes a row or the event is
// the user part of a stack. Events of no decoder's provider (the session's own header events) are
// ignored. A refused event is counted decode failed; a decoder that throws is counted and the
// consumer goes on. `headers`, when given, counts the decoded events. `first` runs once, on the
// consumer's thread, at the first event of any provider: the trace delivers. Must not throw. Never
// blocks.
class CaptureSink final : public native::EtwEventSink {
 public:
  CaptureSink(std::vector<std::unique_ptr<Decoder>> decoders, etw::LayoutLookup lookup,
              std::shared_ptr<RecordChannel> channel, std::function<void()> first = {},
              std::shared_ptr<HeaderProcesses> headers = {});
  CaptureSink(const CaptureSink&) = delete;
  CaptureSink& operator=(const CaptureSink&) = delete;
  CaptureSink(CaptureSink&&) = delete;
  CaptureSink& operator=(CaptureSink&&) = delete;
  ~CaptureSink() = default;

  void OnEvent(const native::EtwEvent& event) noexcept override;

 private:
  // The event's stack as the draft's part, behind its match id when it has one.
  void SetStack(const native::EtwEvent& event, Draft& draft);

  std::vector<std::unique_ptr<Decoder>> decoders_;
  etw::SchemaCache schemas_;
  std::shared_ptr<RecordChannel> channel_;
  std::function<void()> first_;  // Empty once it ran.
  std::shared_ptr<HeaderProcesses> headers_;
  // SetStack's match id and addresses, which the draft views until its push.
  std::array<std::uint64_t, native::kMaxEtwStackFrames + 1> matched_{};
};

}  // namespace qi::capture
