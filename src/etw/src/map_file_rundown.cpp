#include "qi/etw/map_file_rundown.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/native/elevation.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;  // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorCancelled = 1223;  // ERROR_CANCELLED
constexpr std::uint32_t kErrorTimeout = 1460;    // ERROR_TIMEOUT
constexpr std::uint32_t kRundownBufferKib = 256;
constexpr std::uint32_t kRundownMinimumBuffers = 64;
constexpr std::uint32_t kRundownMaximumBuffers = 256;
constexpr std::chrono::seconds kDrainBound{10};
constexpr std::chrono::milliseconds kStopPoll{100};
constexpr unsigned kByteBits = 8;

// UTF-16LE bytes as text, one character per code unit.
[[nodiscard]] std::wstring Utf16(std::span<const std::byte> bytes) {
  std::wstring text;
  text.reserve(bytes.size() / 2);
  for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
    const std::span<const std::byte> unit = bytes.subspan(i, 2);
    text.push_back(static_cast<wchar_t>(static_cast<unsigned>(unit.front()) |
                                        (static_cast<unsigned>(unit.back()) << kByteBits)));
  }
  return text;
}

// The collector, fed on the consumer thread; read once the thread has ended.
class CollectingSink final : public native::EtwEventSink {
 public:
  void OnEvent(const native::EtwEvent& event) noexcept override {
    delivering_.store(true);
    try {
      collector_.Add(event);
    } catch (const std::exception&) {
      failed_ = true;  // Out of memory: the views read so far stand, the rundown fails.
    }
  }

  // An event has arrived: ProcessTrace is delivering. Any thread.
  [[nodiscard]] bool delivering() const noexcept { return delivering_.load(); }
  // Read once the consumer thread has ended.
  [[nodiscard]] const RundownCollector& collector() const noexcept { return collector_; }
  [[nodiscard]] bool failed() const noexcept { return failed_; }

 private:
  std::atomic<bool> delivering_{false};
  RundownCollector collector_;
  bool failed_ = false;
};

// Polls `done` until it is true, `stop` is requested or kDrainBound passes.
template <typename Done>
[[nodiscard]] Result<void> WaitFor(const Done& done, const std::stop_token& stop,
                                   std::wstring_view what) {
  const auto deadline = std::chrono::steady_clock::now() + kDrainBound;
  while (!done()) {
    if (stop.stop_requested()) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"map-file rundown canceled"));
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(
          Error::Win32(kErrorTimeout, std::format(L"map-file rundown: {} within 10 s", what)));
    }
  }
  return {};
}

}  // namespace

SessionSpec MapFileRundownSession() {
  return {
      .kind = L"rundown",
      .mode = native::EtwLoggerMode::kSystemLogger,
      .providers = {},
      .classic_flags = classic_flag::kImageLoad | classic_flag::kVaMap | classic_flag::kFileIoInit,
      .buffer_kib = kRundownBufferKib,
      .minimum_buffers = kRundownMinimumBuffers,
      .maximum_buffers = kRundownMaximumBuffers,
      .flush_timer = std::chrono::seconds{1},
      .stacks = false};
}

void RundownCollector::Add(const native::EtwEvent& event) {
  if (event.provider != kFileIoClass) {
    return;
  }
  switch (event.opcode) {
    case file_io::kMapFileRundownStart: {
      const Result<MapFileFields> map = ReadMapFile(event.payload, event.pointer_size);
      if (!map) {
        ++failures_;
        return;
      }
      views_.push_back(View{.pid = map->pid,
                            .base = map->view_base,
                            .size = map->view_size,
                            .file_key = map->file_key});
      return;
    }
    case file_io::kName:
    case file_io::kFileCreate:
    case file_io::kFileRundown: {
      const Result<FileNameFields> name = ReadFileName(event.payload, event.pointer_size);
      if (!name) {
        ++failures_;
        return;
      }
      if (!name->name.empty()) {
        names_.insert_or_assign(name->file_object, Utf16(name->name));
      }
      return;
    }
    default:
      return;
  }
}

std::vector<MappedView> RundownCollector::Views() const {
  std::vector<MappedView> views;
  views.reserve(views_.size());
  for (const View& view : views_) {
    const auto name = names_.find(view.file_key);
    views.push_back(MappedView{.pid = view.pid,
                               .base = view.base,
                               .size = view.size,
                               .nt_path = name != names_.end() ? name->second : std::wstring()});
  }
  return views;
}

Result<std::vector<MappedView>> RunMapFileRundown(workers::Workers& workers,
                                                  const std::stop_token& stop) {
  const Result<native::Elevation> elevation = native::QueryElevation();
  if (!elevation || !elevation->elevated) {
    return std::unexpected(
        Error::Win32(kErrorAccessDenied, L"map-file rundown: administrator rights needed"));
  }
  const Result<ProcessKey> owner = ThisProcessKey();
  if (!owner) {
    return std::unexpected(owner.error());
  }
  const SessionSpec spec = MapFileRundownSession();
  Result<Session> session = Session::Start(spec, *owner);
  if (!session) {
    return std::unexpected(session.error());
  }
  auto sink = std::make_shared<CollectingSink>();
  Result<std::shared_ptr<TraceSource>> source = OpenRealTimeSource(session->name(), sink);
  if (!source) {
    return std::unexpected(source.error());
  }
  // The session's stop ends ProcessTrace once the last buffer is delivered: that end is expected.
  Result<Consumer> consumer =
      Consumer::Start(workers, spec.kind, *std::move(source), [](const Error& /*error*/) {});
  if (!consumer) {
    return std::unexpected(consumer.error());
  }
  // A session stopped before ProcessTrace runs is assumed (not measured) to deliver nothing.
  const Result<void> started = WaitFor(
      [&sink] {
        if (sink->delivering()) {
          return true;
        }
        std::this_thread::sleep_for(kStopPoll);
        return false;
      },
      stop, L"no event arrived");
  if (!started) {
    consumer->Close();
    return std::unexpected(started.error());
  }
  session->Stop();
  const Result<void> drained = WaitFor([&consumer] { return consumer->WaitEnded(kStopPoll); }, stop,
                                       L"the consumer did not drain");
  if (!drained) {
    consumer->Close();
    return std::unexpected(drained.error());
  }
  if (sink->failed()) {
    return std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown: out of memory"));
  }
  return sink->collector().Views();
}

std::size_t MapFileRundown::waiting() {
  const std::scoped_lock lock(mutex_);
  return waiting_;
}

Result<std::vector<MappedView>> MapFileRundown::Views(const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  if (running_) {
    const std::shared_ptr<Pending> shared = running_;
    ++waiting_;
    const bool done = changed_.wait(lock, stop, [&shared] { return shared->result.has_value(); });
    --waiting_;
    if (!done) {
      return std::unexpected(Error::Win32(kErrorCancelled, L"map-file rundown canceled"));
    }
    return *shared->result;
  }
  const auto mine = std::make_shared<Pending>();
  running_ = mine;
  lock.unlock();
  Result<std::vector<MappedView>> result =
      std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown"));
  try {
    result = run_(stop);
  } catch (const std::exception&) {
    result = std::unexpected(
        Error::Win32(kErrorOutOfMemory, L"map-file rundown: " + CurrentExceptionText()));
  }
  lock.lock();
  mine->result = result;
  running_.reset();
  lock.unlock();
  changed_.notify_all();
  return result;
}

}  // namespace qi::etw
