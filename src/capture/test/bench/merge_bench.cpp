// qi_capture_bench [records per second] [seconds]
//
// Merges and stores synthetic records: once as fast as one thread can, then at the given rate
// (323,000 records a second for 20 s by default) with a producer thread for each channel, as a
// capture runs. Prints the records per second of the first, and of the second the deepest queue,
// what was dropped, the merge's busy share and the store's bytes. Of every 100 records, 24 are file
// operations and their completions and 5 registry operations, both operations with 20-frame
// stacks; the others are the kernel session's initiations and filter callbacks.

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <limits>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "merger.h"
#include "qi/capture/decoders.h"
#include "qi/capture/event_store.h"
#include "qi/capture/merge_counters.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/log_sink.h"
#include "qi/workers/shutdown.h"
#include "qi/workers/workers.h"

namespace qi::capture {
namespace {

using std::chrono::steady_clock;

constexpr std::uint64_t kDefaultRate = 323'000;
constexpr std::uint64_t kDefaultSeconds = 20;
constexpr std::int64_t kFrequency = 10'000'000;
constexpr std::size_t kFrames = 20;
constexpr std::size_t kFiles = 5000;
constexpr std::uint64_t kCycle = 100;
constexpr std::uint64_t kFileShare = 24;  // Of kCycle: operations and completions.
constexpr std::uint64_t kManifestShare = 29;
constexpr std::uint64_t kAddresses = 0xFFFF'A000'0000'0000;
constexpr std::uint64_t kUserCode = 0x7FF6'0000'0000;
constexpr std::uint64_t kSpacing = 0x100;
constexpr std::uint64_t kTurnRecords = 65536;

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
  return static_cast<std::int64_t>(Seconds(time) * static_cast<double>(kFrequency));
}

struct Load {
  std::uint64_t rate = kDefaultRate;  // Records a second, both channels together.
  std::uint64_t seconds = kDefaultSeconds;
};

// Makes the records of one run. The parts view its buffers.
class Generator {
 public:
  Generator() {
    constexpr std::size_t kDirectories = 100;
    constexpr std::uint64_t kStep = 0x1234;
    for (std::size_t i = 0; i < kFiles; ++i) {
      std::vector<std::byte>& path = paths_.emplace_back();
      for (const char c : std::format(R"(\Device\HarddiskVolume9\mock\directory{}\file{}.txt)",
                                      i % kDirectories, i)) {
        path.push_back(static_cast<std::byte>(c));
        path.push_back(std::byte{0});
      }
    }
    for (std::size_t i = 0; i < kFrames; ++i) {
      stack_.at(i) = kUserCode + (i * kStep);
    }
  }

  // Whether record `number` comes through the manifest channel.
  [[nodiscard]] static bool IsManifest(std::uint64_t number) noexcept {
    return number % kCycle < kManifestShare;
  }

  [[nodiscard]] Draft Make(std::uint64_t number, steady_clock::duration at) const {
    constexpr std::uint64_t kProcesses = 50;
    constexpr std::uint64_t kThreads = 400;
    constexpr std::uint64_t kIrps = 1000;
    constexpr std::uint64_t kPerFile = 8;  // Four operations and their completions.
    const std::uint64_t place = number % kCycle;
    const std::uint64_t cycle = number / kCycle;
    Draft draft;
    RawRecord& record = draft.record;
    record.time = Ticks(at);
    record.pid = static_cast<std::uint32_t>(4 * (1 + (number % kProcesses)));
    record.tid = static_cast<std::uint32_t>(4 * (1 + (number % kThreads)));
    if (place < kFileShare) {
      // Four operations on a file: its create, then three reads.
      const std::uint64_t pair = (cycle * kFileShare / 2) + (place / 2);
      const std::uint64_t file = (cycle + (place / kPerFile)) % kFiles;
      record.source = Source::kFile;
      record.irp = kAddresses + ((pair % kIrps) * kSpacing);
      if (place % 2 == 1) {
        record.operation = Operation::kFileOperationEnd;
        record.flags = record_flag::kHasStatus;
        return draft;
      }
      record.operation = place % kPerFile == 0 ? Operation::kFileCreate : Operation::kFileRead;
      record.object = kAddresses + ((kFiles + file) * kSpacing);
      record.key = kAddresses + (((2 * kFiles) + file) * kSpacing);
      if (record.operation == Operation::kFileCreate) {
        draft.parts.at(PartIndex(Part::kName)) = paths_.at(file);
      }
      AddStack(draft);
      return draft;
    }
    if (place < kManifestShare) {
      record.source = Source::kRegistry;
      record.operation = Operation::kRegOpenKey;
      record.flags = record_flag::kHasStatus;
      record.object = kAddresses + (number % kFiles);
      draft.parts.at(PartIndex(Part::kName)) = paths_.at((cycle + place) % kFiles);
      AddStack(draft);
      return draft;
    }
    record.source = Source::kKernelFile;
    record.object = kAddresses + ((kFiles + (cycle % kFiles)) * kSpacing);
    record.key = kAddresses + (((2 * kFiles) + (cycle % kFiles)) * kSpacing);
    record.irp = kAddresses + ((number % kIrps) * kSpacing);
    record.operation =
        place % 4 == 0 ? Operation::kFilterOperation : Operation::kKernelFileOperation;
    record.info = irp_major::kDeviceControl;
    return draft;
  }

 private:
  void AddStack(Draft& draft) const {
    draft.record.stack_frame_bytes = sizeof(std::uint64_t);
    draft.parts.at(PartIndex(Part::kStack)) = std::as_bytes(std::span(stack_));
  }

  std::vector<std::vector<std::byte>> paths_;
  std::array<std::uint64_t, kFrames> stack_{};
};

[[nodiscard]] detail::MergeOptions Options() {
  detail::MergeOptions options;
  options.frequency = kFrequency;
  return options;
}

[[nodiscard]] StoreLimits Limits() {
  return DefaultStoreLimits(std::numeric_limits<std::uint64_t>::max());
}

void PrintStore(const EventStore& store, const MergeCounters& counters) {
  const StoreBytes bytes = store.RetainedBytes();
  Print(std::format(
      "  rows {}, discarded {}, held at most {} records\n"
      "  retained {} bytes: chunks {}, strings {}, processes {}, modules {}, frames {}, "
      "indexes {}\n",
      store.Stored(), store.Discarded(), counters.peak_held, bytes.Total(), bytes.chunks,
      bytes.strings, bytes.processes, bytes.modules, bytes.frames, bytes.indexes));
}

// Moves `channel`'s records into the merger, a turn's at most, as the capture does; how many.
std::uint64_t Drain(RecordChannel& channel, Channel which, detail::Merger& merger) {
  std::uint64_t taken = 0;
  while (taken < kTurnRecords &&
         channel.TryPop([&](const RawRecord& record, const PartReader& parts) {
           merger.Add(which, record, parts);
         })) {
    ++taken;
  }
  return taken;
}

void FlatOut(const Generator& generator, const Load& load) {
  EventStore store(Limits());
  detail::Merger merger(Options(), OpenObjects{}, {}, store);
  RecordChannel manifest(kDefaultChannelLimits);
  RecordChannel kernel(kDefaultChannelLimits);
  constexpr std::uint64_t kTurn = 8192;
  const std::uint64_t total = load.rate * load.seconds;
  const auto at = [&load](std::uint64_t number) {
    return std::chrono::duration_cast<steady_clock::duration>(std::chrono::duration<double>(
        static_cast<double>(number) / static_cast<double>(load.rate)));
  };
  steady_clock::duration merging{};
  for (std::uint64_t number = 0; number < total;) {
    const std::uint64_t end = std::min(number + kTurn, total);
    for (; number < end; ++number) {
      const Draft draft = generator.Make(number, at(number));
      (Generator::IsManifest(number) ? manifest : kernel).Push(draft);
    }
    const auto begin = steady_clock::now();
    static_cast<void>(Drain(kernel, Channel::kKernel, merger));
    static_cast<void>(Drain(manifest, Channel::kManifest, merger));
    merger.Advance(Ticks(at(number)));
    merging += steady_clock::now() - begin;
  }
  const std::size_t held = merger.Counters().held;
  const auto begin = steady_clock::now();
  while (merger.Flush(kTurn)) {
  }
  const steady_clock::duration last = steady_clock::now() - begin;
  merging += last;
  Print(std::format(
      "flat out: {} records in {:.2f} s: {:.0f} records/s; the {} held at the end "
      "stored in {:.2f} s\n",
      total, Seconds(merging), static_cast<double>(total) / Seconds(merging), held, Seconds(last)));
  PrintStore(store, merger.Counters());
}

// Pushes one channel's share of `load`.
void Produce(const Generator& generator, RecordChannel& channel, bool manifest, const Load& load,
             steady_clock::time_point begin) {
  constexpr std::chrono::milliseconds kBeat{10};
  std::uint64_t number = 0;
  for (auto due = begin; due < begin + std::chrono::seconds(load.seconds); due += kBeat) {
    std::this_thread::sleep_until(due);
    const auto until =
        static_cast<std::uint64_t>(Seconds(due - begin) * static_cast<double>(load.rate));
    for (; number < until; ++number) {
      if (Generator::IsManifest(number) == manifest) {
        channel.Push(generator.Make(number, steady_clock::now() - begin));
      }
    }
  }
}

void AtRate(const Generator& generator, const Load& load) {
  constexpr std::chrono::milliseconds kIdle{25};  // The capture's wait on empty channels.
  constexpr double kPercent = 100;
  NoLog log;
  EventStore store(Limits());
  detail::Merger merger(Options(), OpenObjects{}, {}, store);
  RecordChannel manifest(kDefaultChannelLimits);
  RecordChannel kernel(kDefaultChannelLimits);
  std::atomic<int> producing{2};
  workers::Workers workers({}, log);
  const auto begin = steady_clock::now();
  for (const bool is_manifest : {true, false}) {
    static_cast<void>(workers.Dedicated(is_manifest ? L"bench-manifest" : L"bench-kernel",
                                        [&, is_manifest](const std::stop_token& /*stop*/) {
                                          Produce(generator, is_manifest ? manifest : kernel,
                                                  is_manifest, load, begin);
                                          --producing;
                                        }));
  }
  std::size_t deepest = 0;
  std::uint64_t taken = 0;
  steady_clock::duration busy{};
  while (producing.load() != 0 || manifest.Queued() + kernel.Queued() != 0) {
    const auto turn = steady_clock::now();
    deepest = std::max({deepest, manifest.Queued(), kernel.Queued()});
    const std::uint64_t turn_records =
        Drain(kernel, Channel::kKernel, merger) + Drain(manifest, Channel::kManifest, merger);
    taken += turn_records;
    const bool emptied = turn_records < kTurnRecords;
    if (emptied) {
      merger.Advance(Ticks(turn - begin));
    }
    busy += steady_clock::now() - turn;
    if (emptied) {
      std::this_thread::sleep_for(kIdle);
    }
  }
  const double elapsed = Seconds(steady_clock::now() - begin);
  Print(
      std::format("at {} records/s for {} s: {:.0f} records/s taken, merge busy {:.1f} %, deepest "
                  "queue {}, dropped {}, late {}\n",
                  load.rate, load.seconds, static_cast<double>(taken) / elapsed,
                  kPercent * Seconds(busy) / elapsed, deepest,
                  manifest.Losses().dropped + kernel.Losses().dropped, merger.Counters().late));
  PrintStore(store, merger.Counters());
  workers.Shutdown(workers::Trigger::kRunEnd);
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
    const qi::capture::Generator generator;
    qi::capture::FlatOut(generator, load);
    qi::capture::AtRate(generator, load);
    return EXIT_SUCCESS;
  } catch (const std::exception& error) {
    static_cast<void>(std::fputs(error.what(), stderr));
    return EXIT_FAILURE;
  }
}
