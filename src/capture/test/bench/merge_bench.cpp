// qi_capture_bench [records per second] [seconds]
//
// Merges and stores synthetic records (bench_records.h): once as fast as one thread can, then at
// the given rate (323,000 records a second for 20 s by default) with a producer thread for each
// channel. Both run the capture's own loop (detail::MergePump). Prints the records per second of
// the first, and of the second the merge's share of a core, its longest turn in wall and processor
// time, each channel's deepest queue and what was dropped; of both, the bytes retained. Then opens
// and closes of keys, once all at one address: the merge's processor time for a second of them.

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#include "bench_records.h"
#include "merge_pump.h"
#include "merger.h"
#include "qi/capture/event_store.h"
#include "qi/capture/merge_counters.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/log_sink.h"
#include "qi/native/testing/thread_cycles.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::steady_clock;

constexpr std::uint64_t kDefaultRate = 323'000;
constexpr std::uint64_t kDefaultSeconds = 20;

class NoLog final : public LogSink {
 public:
  [[nodiscard]] bool Enabled(LogLevel /*level*/) const noexcept override { return false; }
  void Write(LogLevel /*level*/, std::wstring_view /*component*/,
             std::wstring_view /*message*/) noexcept override {}
};

void Print(const std::string& text) {
  static_cast<void>(std::fputs(text.c_str(), stdout));
  static_cast<void>(std::fflush(stdout));
}

[[nodiscard]] double Seconds(steady_clock::duration time) {
  return std::chrono::duration<double>(time).count();
}

[[nodiscard]] std::int64_t Ticks(steady_clock::duration time) {
  return static_cast<std::int64_t>(Seconds(time) * static_cast<double>(bench::kFrequency));
}

struct Load {
  std::uint64_t rate = kDefaultRate;  // Records a second, both channels together.
  std::uint64_t seconds = kDefaultSeconds;
};

[[nodiscard]] detail::MergeOptions Options() {
  detail::MergeOptions options;
  options.frequency = bench::kFrequency;
  return options;
}

[[nodiscard]] StoreLimits Limits() {
  return DefaultStoreLimits(std::numeric_limits<std::uint64_t>::max());
}

void PrintStore(const EventStore& store, const detail::Merger& merger) {
  const MergeBytes merge = merger.RetainedBytes();
  const StoreBytes bytes = store.RetainedBytes();
  Print(std::format(
      "  rows {}, discarded {}, held at most {} records\n"
      "  retained {} bytes: chunks {}, strings {}, processes {}, modules {}, frames {}, "
      "indexes {}\n"
      "  merge {} bytes: window {}, names {}, processes {}, filter passes {}\n",
      store.Stored(), store.Discarded(), merger.Counters().peak_held, bytes.Total(), bytes.chunks,
      bytes.strings, bytes.processes, bytes.modules, bytes.frames, bytes.indexes, merge.Total(),
      merge.window, merge.names, merge.processes, merge.filter_passes));
}

// Loads the modules that the records' stacks lie in.
void LoadImages(const bench::Records& records, RecordChannel& manifest, detail::Merger& merger) {
  for (std::uint64_t number = 0; number < bench::Records::Images(); ++number) {
    manifest.Push(records.Image(number));
    static_cast<void>(manifest.TryPop([&](const RawRecord& record, const PartReader& parts) {
      merger.Add(Channel::kManifest, record, parts);
    }));
  }
}

// The cycles ThreadCycles counts in a second of this thread's run, the most of several short
// spins: a spin that was preempted counts fewer.
[[nodiscard]] double CyclesPerSecond() {
  constexpr int kSpins = 20;
  constexpr std::chrono::milliseconds kSpin{5};
  double most = 1;
  for (int i = 0; i < kSpins; ++i) {
    const auto begin = steady_clock::now();
    const std::uint64_t cycles = native::testing::ThreadCycles();
    while (steady_clock::now() - begin < kSpin) {
    }
    const auto ran = static_cast<double>(native::testing::ThreadCycles() - cycles);
    most = std::max(most, ran / Seconds(steady_clock::now() - begin));
  }
  return most;
}

// The wall and processor time since its construction on this thread.
class Timer {
 public:
  [[nodiscard]] double Wall() const { return Seconds(steady_clock::now() - begin_); }
  [[nodiscard]] double Processor(double cycles_per_second) const {
    return static_cast<double>(native::testing::ThreadCycles() - cycles_) / cycles_per_second;
  }

 private:
  steady_clock::time_point begin_ = steady_clock::now();
  std::uint64_t cycles_ = native::testing::ThreadCycles();
};

// The wall and processor time of the pump's turns.
struct Turns {
  double wall = 0;
  double processor = 0;
  double longest_wall = 0;
  double longest_processor = 0;

  void Add(double turn_wall, double turn_processor) noexcept {
    wall += turn_wall;
    processor += turn_processor;
    longest_wall = std::max(longest_wall, turn_wall);
    longest_processor = std::max(longest_processor, turn_processor);
  }
};

void FlatOut(const bench::Records& records, const Load& load) {
  EventStore store(Limits());
  detail::Merger merger(Options(), OpenObjects{}, {}, store);
  RecordChannel manifest(kManifestChannelLimits);
  RecordChannel kernel(kKernelChannelLimits);
  LoadImages(records, manifest, merger);
  const std::uint64_t total = load.rate * load.seconds;
  std::int64_t time = 0;
  const std::function<std::int64_t()> now = [&time] { return time; };
  detail::MergePump pump({.kernel = &kernel, .manifest = &manifest}, merger, now);
  const double cycles_per_second = CyclesPerSecond();
  Turns turns;
  for (std::uint64_t number = 0; number < total;) {
    const std::uint64_t end = std::min(number + detail::MergePump::kChannelRecords, total);
    for (; number < end; ++number) {
      time = static_cast<std::int64_t>(static_cast<double>(number) * bench::kFrequency /
                                       static_cast<double>(load.rate));
      Draft draft = records.Make(number);
      draft.record.time = time;
      (bench::Records::IsManifest(number) ? manifest : kernel).Push(draft);
    }
    for (bool idle = false; !idle;) {
      const Timer timer;
      idle = pump.Run().idle;
      turns.Add(timer.Wall(), timer.Processor(cycles_per_second));
    }
  }
  const std::size_t held = merger.Counters().held;
  const Timer timer;
  while (merger.Flush(detail::MergePump::kTurnStores)) {
  }
  const double last = timer.Wall();
  turns.Add(last, timer.Processor(cycles_per_second));
  Print(std::format(
      "flat out: {} records in {:.2f} s: {:.0f} records/s, {:.0f} a second of processor time; the "
      "{} held at the end stored in {:.2f} s\n",
      total, turns.wall, static_cast<double>(total) / turns.wall,
      static_cast<double>(total) / turns.processor, held, last));
  PrintStore(store, merger);
}

// Pushes one channel's share of `load`.
void Produce(const bench::Records& records, RecordChannel& channel, bool manifest, const Load& load,
             steady_clock::time_point begin) {
  constexpr std::chrono::milliseconds kBeat{10};
  std::uint64_t number = 0;
  for (auto due = begin; due < begin + std::chrono::seconds(load.seconds); due += kBeat) {
    std::this_thread::sleep_until(due);
    const auto until =
        static_cast<std::uint64_t>(Seconds(due - begin) * static_cast<double>(load.rate));
    for (; number < until; ++number) {
      if (bench::Records::IsManifest(number) == manifest) {
        Draft draft = records.Make(number);
        draft.record.time = Ticks(steady_clock::now() - begin);
        channel.Push(draft);
      }
    }
  }
}

void AtRate(const bench::Records& records, const Load& load) {
  constexpr std::chrono::milliseconds kIdle{25};  // The capture's wait on empty channels.
  constexpr double kPercent = 100;
  constexpr double kMilliseconds = 1000;
  NoLog log;
  EventStore store(Limits());
  detail::Merger merger(Options(), OpenObjects{}, {}, store);
  RecordChannel manifest(kManifestChannelLimits);
  RecordChannel kernel(kKernelChannelLimits);
  LoadImages(records, manifest, merger);
  const double cycles_per_second = CyclesPerSecond();
  std::atomic<int> producing{2};
  workers::Workers workers({}, log);
  const auto begin = steady_clock::now();
  for (const bool is_manifest : {true, false}) {
    static_cast<void>(workers.Dedicated(is_manifest ? L"bench-manifest" : L"bench-kernel",
                                        [&, is_manifest](const std::stop_token& /*stop*/) {
                                          Produce(records, is_manifest ? manifest : kernel,
                                                  is_manifest, load, begin);
                                          --producing;
                                        }));
  }
  const std::function<std::int64_t()> now = [begin] { return Ticks(steady_clock::now() - begin); };
  detail::MergePump pump({.kernel = &kernel, .manifest = &manifest}, merger, now);
  Turns turns;
  std::size_t deepest_kernel = 0;
  std::size_t deepest_manifest = 0;
  std::uint64_t taken = 0;
  while (producing.load() != 0 || manifest.Queued() + kernel.Queued() != 0) {
    deepest_kernel = std::max(deepest_kernel, kernel.Queued());
    deepest_manifest = std::max(deepest_manifest, manifest.Queued());
    const Timer timer;
    const detail::MergePump::Turn turn = pump.Run();
    turns.Add(timer.Wall(), timer.Processor(cycles_per_second));
    taken += turn.taken;
    if (turn.idle) {
      std::this_thread::sleep_for(kIdle);
    }
  }
  const double elapsed = Seconds(steady_clock::now() - begin);
  Print(std::format(
      "at {} records/s for {} s: {:.0f} records/s taken, merge busy {:.1f} % of a core in wall "
      "time and {:.1f} % in processor time\n"
      "  longest turn {:.1f} ms in wall time, {:.1f} ms in processor time\n"
      "  deepest queue: kernel {} of {}, manifest {} of {}; dropped {}, late {}\n",
      load.rate, load.seconds, static_cast<double>(taken) / elapsed,
      kPercent * turns.wall / elapsed, kPercent * turns.processor / elapsed,
      kMilliseconds * turns.longest_wall, kMilliseconds * turns.longest_processor, deepest_kernel,
      kernel.limits().records, deepest_manifest, manifest.limits().records,
      manifest.Losses().dropped + kernel.Losses().dropped, merger.Counters().late));
  PrintStore(store, merger);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// Opens and closes keys with a full reorder window, by turns at `addresses` addresses.
void OpenAndCloseKeys(std::uint64_t addresses) {
  constexpr std::int64_t kPairs = 10'000;  // An open and a close, each second.
  constexpr std::int64_t kApart = bench::kFrequency / kPairs;
  constexpr std::int64_t kFilled = 2 * bench::kFrequency;
  constexpr std::uint64_t kObjects = 0xFFFF'A000'0000'0000;
  constexpr std::uint64_t kSpacing = 0x100;
  constexpr std::int64_t kTurn = 64;  // Pairs.
  constexpr double kMilliseconds = 1000;
  EventStore store(Limits());
  detail::Merger merger(Options(), OpenObjects{}, {}, store);
  RecordChannel channel(kManifestChannelLimits);
  struct Use {
    Operation operation;
    std::int64_t time;
    std::uint64_t object;
  };
  const auto add = [&](const Use& use) {
    Draft draft;
    draft.record.source = Source::kRegistry;
    draft.record.operation = use.operation;
    draft.record.flags = record_flag::kHasStatus;
    draft.record.time = use.time;
    draft.record.object = use.object;
    channel.Push(draft);
    static_cast<void>(channel.TryPop([&](const RawRecord& record, const PartReader& parts) {
      merger.Add(Channel::kManifest, record, parts);
    }));
  };
  struct Span {
    std::int64_t from;
    std::int64_t to;
  };
  const auto run = [&](const Span& times) {
    for (std::int64_t pair = times.from / kApart; pair < times.to / kApart; ++pair) {
      const std::int64_t time = pair * kApart;
      const std::uint64_t object =
          kObjects + ((static_cast<std::uint64_t>(pair) % addresses) * kSpacing);
      add({.operation = Operation::kRegOpenKey, .time = time, .object = object});
      add({.operation = Operation::kRegCloseKey, .time = time + (kApart / 2), .object = object});
      if (pair % kTurn == 0) {
        static_cast<void>(merger.Advance(time));
      }
    }
  };
  run({.from = kApart, .to = kFilled});
  const double cycles_per_second = CyclesPerSecond();
  const Timer timer;
  run({.from = kFilled, .to = kFilled + bench::kFrequency});
  Print(
      std::format("{} opens and closes of keys a second at {} addresses: {:.0f} ms of processor "
                  "time a second\n",
                  kPairs, addresses, kMilliseconds * timer.Processor(cycles_per_second)));
}

// The first of `arguments`, or `otherwise` without a number there.
[[nodiscard]] std::uint64_t Number(std::span<char*> arguments, std::uint64_t otherwise) {
  if (arguments.empty()) {
    return otherwise;
  }
  const std::string_view text(arguments.front());
  std::uint64_t value = 0;
  const std::from_chars_result read =
      std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value);
  return read.ec == std::errc() && value != 0 ? value : otherwise;
}

}  // namespace
}  // namespace qi::capture

int main(int argc, char** argv) {
  try {
    const std::span given(argv, static_cast<std::size_t>(argc));
    const std::span arguments = given.subspan(std::min<std::size_t>(1, given.size()));
    const qi::capture::Load load{.rate = qi::capture::Number(arguments, qi::capture::kDefaultRate),
                                 .seconds = qi::capture::Number(
                                     arguments.subspan(std::min<std::size_t>(1, arguments.size())),
                                     qi::capture::kDefaultSeconds)};
    const qi::capture::bench::Records records;
    qi::capture::FlatOut(records, load);
    qi::capture::AtRate(records, load);
    constexpr std::uint64_t kManyKeys = 512;
    qi::capture::OpenAndCloseKeys(1);
    qi::capture::OpenAndCloseKeys(kManyKeys);
    return EXIT_SUCCESS;
  } catch (const std::exception& error) {
    static_cast<void>(std::fputs(error.what(), stderr));
    return EXIT_FAILURE;
  }
}
