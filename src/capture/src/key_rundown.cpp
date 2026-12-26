#include "key_rundown.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/capture/capture_sessions.h"
#include "qi/capture/decoders.h"
#include "qi/capture/key_block_names.h"
#include "qi/capture/raw_record.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/rundown_session.h"
#include "qi/etw/schema_cache.h"
#include "qi/etw/session.h"
#include "qi/native/etw_calls.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kBufferKib = 256;
constexpr std::uint32_t kMinimumBuffers = 32;
constexpr std::uint32_t kMaximumBuffers = 128;
// CaptureOptions::attach_bound's measurement: 5 ms was enough in 10 of 10 runs.
constexpr std::chrono::milliseconds kAttachBound{20};
constexpr std::chrono::milliseconds kDrainBound{2000};

// The rundown's events, on the consumer's thread; read once it has ended.
class RundownNames {
 public:
  explicit RundownNames(etw::LayoutLookup lookup) : schemas_(std::move(lookup)) {}

  void Add(const native::EtwEvent& event) {
    lost_ = lost_ || event.provider == etw::kLostEventClass;
    const bool rundown = event.provider == etw::kRegistryClass &&
                         (event.opcode == etw::registry_op::kKcbRundownBegin ||
                          event.opcode == etw::registry_op::kKcbRundownEnd);
    if (!rundown) {
      return;
    }
    const Result<std::optional<Draft>> draft = decoders_.front()->Decode(event, schemas_);
    if (!draft || !*draft) {
      lost_ = true;
      return;
    }
    const RawRecord& record = (*draft)->record;
    names_.push_back({.block = record.object,
                      .time = record.time,
                      .name = Utf16Text((*draft)->parts.at(PartIndex(Part::kName)))});
  }
  [[nodiscard]] bool lost() const noexcept { return lost_; }
  [[nodiscard]] std::vector<KeyBlockName> Take() { return std::exchange(names_, {}); }

 private:
  std::vector<std::unique_ptr<Decoder>> decoders_ = KernelDecoders();
  etw::SchemaCache schemas_;
  bool lost_ = false;
  std::vector<KeyBlockName> names_;
};

}  // namespace

etw::SessionSpec KeyRundownSpec() {
  return {.kind = L"keys",
          .mode = native::EtwLoggerMode::kSystemLogger,
          .providers = {},
          .classic_flags = etw::classic_flag::kRegistry,
          .buffer_kib = kBufferKib,
          .minimum_buffers = kMinimumBuffers,
          .maximum_buffers = kMaximumBuffers,
          .flush_timer = std::chrono::seconds{1},
          .stacks = false};
}

KeyRundown::KeyRundown(workers::Workers& workers, LogSink& log,
                       std::shared_ptr<CaptureBackend> backend)
    : backend_(std::move(backend)),
      session_(workers, log, backend_,
               {.what = L"registry key rundown",
                .spec = KeyRundownSpec(),
                .attach_bound = kAttachBound,
                .needs_event = false,
                .drain_bound = kDrainBound}) {}

KeyBlockNames KeyRundown::Read(const std::stop_token& stop) {
  const auto names = std::make_shared<RundownNames>(backend_->Layouts());
  const Result<etw::RundownSession::End> end =
      session_.Run([names](const native::EtwEvent& event) { names->Add(event); }, stop);
  if (!end) {
    return {.names = {}, .incomplete = end.error().ToString()};
  }
  const bool complete = end->losses && end->losses->events_lost == 0 &&
                        end->losses->real_time_buffers_lost == 0 && !names->lost();
  return complete ? KeyBlockNames{.names = names->Take()}
                  : KeyBlockNames{.names = {}, .incomplete = L"events were lost"};
}

}  // namespace qi::capture::detail
