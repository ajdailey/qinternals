#include "qi/etw/map_file_rundown.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/exception_text.h"
#include "qi/common/expected.h"
#include "qi/common/log_sink.h"
#include "qi/etw/classic_events.h"
#include "qi/etw/consumer.h"
#include "qi/etw/session.h"
#include "qi/etw/session_backend.h"
#include "qi/etw/session_lock.h"
#include "qi/native/etw_calls.h"

namespace qi::etw {
namespace {

constexpr std::wstring_view kComponent = L"etw";
constexpr std::wstring_view kRundownKind = L"rundown";
constexpr std::uint32_t kErrorAccessDenied = 5;  // ERROR_ACCESS_DENIED
constexpr std::uint32_t kErrorOutOfMemory = 14;  // ERROR_OUTOFMEMORY: an exception's stand-in.
constexpr std::uint32_t kErrorOperationAborted = 995;  // ERROR_OPERATION_ABORTED
constexpr std::uint32_t kErrorCancelled = 1223;        // ERROR_CANCELLED
constexpr std::uint32_t kErrorTimeout = 1460;          // ERROR_TIMEOUT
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

  // The consumer's end, on its thread: keeps the first error.
  void Ended(const Error& error) noexcept {
    try {
      const std::scoped_lock lock(mutex_);
      if (!ended_) {
        ended_ = error;
      }
    } catch (...) {
      return;  // Out of memory copying the text: the end reads as canceled.
    }
  }
  [[nodiscard]] std::optional<Error> ended() {
    const std::scoped_lock lock(mutex_);
    return ended_;
  }

 private:
  std::atomic<bool> delivering_{false};
  RundownCollector collector_;
  bool failed_ = false;
  std::mutex mutex_;  // Guards ended_; held for no call.
  std::optional<Error> ended_;
};

// The rundown's session, set under its SessionLock, which is held across the session calls only:
// the waits for the first event and for the drain run without it.
struct RundownSessions {
  RundownSessions(workers::Workers& pool, LogSink& sink, std::unique_ptr<SessionBackend> sessions)
      : workers(&pool),
        log(&sink),
        backend(std::move(sessions)),
        session_lock(sink, std::wstring(kComponent), L"map-file rundown",
                     {.locked = [this] { static_cast<void>(StopLocked()); },
                      .by_name = [this] { return backend->StopByName(MapFileRundownSession()); }}) {
  }

  // The session's final losses; nullopt when its stop did not return them, or none runs. Under
  // session_lock.
  std::optional<native::EtwLosses> StopLocked() noexcept {
    const std::unique_ptr<TraceSession> stopping = std::move(session);
    if (!stopping) {
      return std::nullopt;
    }
    return StopSession(*stopping, kRundownKind, *log, kComponent);
  }
  std::optional<native::EtwLosses> Stop() {
    const std::unique_lock lock = session_lock.Lock();
    return StopLocked();
  }

  workers::Workers* workers;
  LogSink* log;
  std::unique_ptr<SessionBackend> backend;
  std::unique_ptr<TraceSession> session;
  SessionLock session_lock;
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

[[nodiscard]] std::chrono::milliseconds Between(std::chrono::steady_clock::time_point from,
                                                std::chrono::steady_clock::time_point to) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(to - from);
}

}  // namespace

SessionSpec MapFileRundownSession() {
  return {.kind = std::wstring(kRundownKind),
          .mode = native::EtwLoggerMode::kSystemLogger,
          .providers = {},
          .classic_flags = classic_flag::kImageLoad | classic_flag::kVaMap |
                           classic_flag::kFileIoInit | classic_flag::kFileIo |
                           classic_flag::kDiskFileIo | classic_flag::kDiskIo,
          .buffer_kib = kRundownBufferKib,
          .minimum_buffers = kRundownMinimumBuffers,
          .maximum_buffers = kRundownMaximumBuffers,
          .flush_timer = std::chrono::seconds{1},
          .stacks = false};
}

bool RundownCounts::Complete() const {
  return losses && losses->events_lost == 0 && losses->real_time_buffers_lost == 0 &&
         lost_notices == 0 && decode_failures == 0 &&
         FileIoEvents(file_io::kMapFileRundownStart) != 0 && image_starts != 0;
}

std::wstring ToText(const RundownCounts& counts) {
  std::wstring text = std::format(
      L"{} map events, {} image start events, name events {} (0), {} (32), {} (36), views named {} "
      L"by name events and {} by image events, {} image names in conflict, {} of {} file keys "
      L"without a name, {} events not decoded, {} loss events, ",
      counts.FileIoEvents(file_io::kMapFileRundownStart), counts.image_starts,
      counts.FileIoEvents(file_io::kName), counts.FileIoEvents(file_io::kFileCreate),
      counts.FileIoEvents(file_io::kFileRundown), counts.views_named_by_event,
      counts.views_named_by_image, counts.image_name_conflicts, counts.keys_without_name,
      counts.view_keys, counts.decode_failures, counts.lost_notices);
  text += counts.losses ? std::format(L"{} events and {} buffers lost", counts.losses->events_lost,
                                      counts.losses->real_time_buffers_lost)
                        : std::wstring(L"events and buffers lost unknown");
  text += std::format(L", start to stop {} ms, stop to drained {} ms", counts.start_to_stop.count(),
                      counts.stop_to_drained.count());
  if (counts.first_failure) {
    text += L"; first not decoded: " + counts.first_failure->ToString();
  }
  return text;
}

void RundownCollector::Fail(const Error& error) {
  ++counts_.decode_failures;
  if (!counts_.first_failure) {
    counts_.first_failure = error;
  }
}

void RundownCollector::AddMap(const native::EtwEvent& event) {
  const Result<MapFileFields> map = ReadMapFile(event.payload, event.pointer_size);
  if (!map) {
    Fail(map.error());
    return;
  }
  views_.push_back(View{
      .pid = map->pid, .base = map->view_base, .size = map->view_size, .file_key = map->file_key});
}

void RundownCollector::AddName(const native::EtwEvent& event) {
  const Result<FileNameFields> name = ReadFileName(event.payload, event.pointer_size);
  if (!name) {
    Fail(name.error());
    return;
  }
  std::wstring& kept = names_[name->file_object];
  if (!name->name.empty()) {
    kept = Utf16(name->name);
  }
}

void RundownCollector::AddImage(const native::EtwEvent& event) {
  ++counts_.image_starts;
  const Result<ImageFields> image = ReadImage(event.payload, event.pointer_size);
  if (!image) {
    Fail(image.error());
    return;
  }
  images_.try_emplace(std::pair(image->pid, image->base), Utf16(image->name));
}

void RundownCollector::CountOther(const native::Guid& provider) {
  const auto found = std::ranges::find(counts_.others, provider, &ProviderEvents::provider);
  if (found != counts_.others.end()) {
    ++found->events;
  } else {
    counts_.others.push_back(ProviderEvents{.provider = provider, .events = 1});
  }
}

void RundownCollector::Add(const native::EtwEvent& event) {
  if (event.provider == kLostEventClass) {
    if (event.opcode >= lost_event::kEvent && event.opcode <= lost_event::kFile) {
      ++counts_.lost_notices;
    }
  }
  if (event.provider == kImageClass && event.opcode == image_op::kRundownStart) {
    AddImage(event);
  }
  if (event.provider != kFileIoClass) {
    CountOther(event.provider);
    return;
  }
  std::uint64_t& events = counts_.file_io.at(event.opcode);
  ++events;
  const auto measure = [&event, first = events == 1](PayloadSizes& sizes) {
    sizes.smallest = first ? event.payload.size() : std::min(sizes.smallest, event.payload.size());
    sizes.largest = std::max(sizes.largest, event.payload.size());
  };
  switch (event.opcode) {
    case file_io::kMapFileRundownStart:
      AddMap(event);
      return;
    case file_io::kName:
      measure(counts_.name_sizes);
      break;
    case file_io::kFileCreate:
      measure(counts_.file_create_sizes);
      break;
    case file_io::kFileRundown:
      measure(counts_.file_rundown_sizes);
      break;
    default:
      return;
  }
  AddName(event);
}

std::wstring_view RundownCollector::EventName(std::uint64_t file_key) const {
  const auto name = names_.find(file_key);
  return name != names_.end() ? std::wstring_view(name->second) : std::wstring_view();
}

std::wstring_view RundownCollector::ImageName(const View& view) const {
  const auto image = images_.find(std::pair(view.pid, view.base));
  return image != images_.end() ? std::wstring_view(image->second) : std::wstring_view();
}

std::map<std::uint64_t, std::wstring_view> RundownCollector::NamesFromImages() const {
  std::map<std::uint64_t, std::wstring_view> names;
  for (const View& view : views_) {
    const std::wstring_view image = ImageName(view);
    if (!image.empty() && EventName(view.file_key).empty()) {
      names.try_emplace(view.file_key, image);
    }
  }
  return names;
}

RundownCounts RundownCollector::Counts() const {
  RundownCounts counts = counts_;
  const std::map<std::uint64_t, std::wstring_view> images = NamesFromImages();
  std::set<std::uint64_t> keys;
  std::set<std::uint64_t> nameless;
  for (const View& view : views_) {
    keys.insert(view.file_key);
    if (!EventName(view.file_key).empty()) {
      ++counts.views_named_by_event;
    } else if (const auto image = images.find(view.file_key); image != images.end()) {
      ++counts.views_named_by_image;
      const std::wstring_view own = ImageName(view);
      if (!own.empty() && own != image->second) {
        ++counts.image_name_conflicts;
      }
    } else {
      nameless.insert(view.file_key);
    }
  }
  counts.view_keys = keys.size();
  counts.keys_without_name = nameless.size();
  return counts;
}

std::vector<MappedView> RundownCollector::Views() const {
  const std::map<std::uint64_t, std::wstring_view> images = NamesFromImages();
  std::vector<MappedView> views;
  views.reserve(views_.size());
  for (const View& view : views_) {
    const std::wstring_view event_name = EventName(view.file_key);
    const auto image = images.find(view.file_key);  // None for a key a name event names.
    const bool from_image = image != images.end();
    views.push_back(MappedView{.pid = view.pid,
                               .base = view.base,
                               .size = view.size,
                               .file_key = view.file_key,
                               .name_event = names_.contains(view.file_key),
                               .image_name = from_image,
                               .nt_path = std::wstring(from_image ? image->second : event_name)});
  }
  return views;
}

namespace {

[[nodiscard]] Result<RundownViews> RunRundown(RundownSessions& sessions,
                                              const std::stop_token& stop) {
  if (!sessions.backend->Elevated()) {
    return std::unexpected(
        Error::Win32(kErrorAccessDenied, L"map-file rundown: administrator rights needed"));
  }
  const SessionSpec spec = MapFileRundownSession();
  auto sink = std::make_shared<CollectingSink>();
  std::shared_ptr<TraceSource> source;
  {
    const std::unique_lock lock = sessions.session_lock.Lock();
    Result<std::unique_ptr<TraceSession>> started = sessions.backend->Start(spec);
    if (!started) {
      return std::unexpected(started.error());
    }
    sessions.session = *std::move(started);
    Result<std::shared_ptr<TraceSource>> opened = sessions.session->Open(sink);
    if (!opened) {
      static_cast<void>(sessions.StopLocked());
      return std::unexpected(opened.error());
    }
    source = *std::move(opened);
  }
  const auto session_started = std::chrono::steady_clock::now();
  // The session's stop ends ProcessTrace once the last buffer is delivered: that end is expected.
  Result<Consumer> consumer = Consumer::Start(*sessions.workers, spec.kind, std::move(source),
                                              [sink](const Error& error) { sink->Ended(error); });
  if (!consumer) {
    static_cast<void>(sessions.Stop());
    return std::unexpected(consumer.error());
  }
  // A session stopped before ProcessTrace runs is assumed (not measured) to deliver nothing.
  const Result<void> started =
      WaitFor([&sink, &consumer] { return sink->delivering() || consumer->WaitEnded(kStopPoll); },
              stop, L"no event arrived");
  if (!started || !sink->delivering()) {
    static_cast<void>(sessions.Stop());
    consumer->Close();
    if (!started) {
      return std::unexpected(started.error());
    }
    // Only a close ends the consumer without `ended`: the stop of shutdown step 2.
    return std::unexpected(
        sink->ended().value_or(Error::Win32(kErrorCancelled, L"map-file rundown canceled")));
  }
  const auto stopping = std::chrono::steady_clock::now();
  const std::optional<native::EtwLosses> losses = sessions.Stop();
  const Result<void> drained = WaitFor([&consumer] { return consumer->WaitEnded(kStopPoll); }, stop,
                                       L"the consumer did not drain");
  if (!drained) {
    consumer->Close();
    return std::unexpected(drained.error());
  }
  if (sink->failed()) {
    return std::unexpected(Error::Win32(kErrorOutOfMemory, L"map-file rundown: out of memory"));
  }
  // The stop ends ProcessTrace with ERROR_OPERATION_ABORTED; any other end lost the views after it.
  // No end at all is a trace closed during the drain: shutdown step 2.
  const Error ended = sink->ended().value_or(
      Error::Win32(kErrorCancelled, L"map-file rundown canceled: the trace was closed"));
  if (ended.code() != kErrorOperationAborted) {
    return std::unexpected(ended);
  }
  RundownViews result{.views = sink->collector().Views(), .counts = sink->collector().Counts()};
  result.counts.losses = losses;
  result.counts.start_to_stop = Between(session_started, stopping);
  result.counts.stop_to_drained = Between(stopping, std::chrono::steady_clock::now());
  if (!result.counts.Complete()) {
    sessions.log->Write(LogLevel::kWarn, kComponent,
                        L"map-file rundown incomplete: " + ToText(result.counts));
  }
  return result;
}

}  // namespace

MapFileRundown::Run MakeMapFileRundownRun(workers::Workers& workers, LogSink& log,
                                          std::unique_ptr<SessionBackend> backend) {
  auto sessions = std::make_shared<RundownSessions>(workers, log, std::move(backend));
  sessions->session_lock.StopAtShutdown(workers, L"map-file rundown", sessions);
  return [sessions](const std::stop_token& stop) { return RunRundown(*sessions, stop); };
}

MapFileRundown::MapFileRundown(Run run, Clock now) : run_(std::move(run)), now_(std::move(now)) {
  if (!now_) {
    now_ = [] { return std::chrono::steady_clock::now(); };
  }
}

std::size_t MapFileRundown::waiting() {
  const std::scoped_lock lock(mutex_);
  return waiting_;
}

Result<RundownViews> MapFileRundown::Views(const std::stop_token& stop,
                                           std::chrono::milliseconds reuse) {
  std::unique_lock lock(mutex_);
  if (kept_) {
    const auto age = now_() - kept_->ended;
    if (age >= kMaxRundownReuse) {
      kept_.reset();
    } else if (age < std::min<std::chrono::steady_clock::duration>(reuse, kMaxRundownReuse)) {
      return kept_->views;
    }
  }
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
  Result<RundownViews> result =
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
  if (result && result->counts.Complete()) {
    kept_ = Kept{.views = *result, .ended = now_()};
  }
  lock.unlock();
  changed_.notify_all();
  return result;
}

}  // namespace qi::etw
