#include "bench_records.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <vector>

#include "qi/capture/decoders.h"
#include "qi/capture/hash_index.h"
#include "qi/capture/raw_record.h"

namespace qi::capture::bench {
namespace {

constexpr std::size_t kFiles = 5000;
constexpr std::size_t kStacks = 16384;
constexpr std::uint64_t kCycle = 100;
constexpr std::uint64_t kFileShare = 24;       // Of kCycle: operations and completions.
constexpr std::uint64_t kOperationShare = 29;  // With the registry operations.
constexpr std::uint64_t kManifestShare = 31;   // With the user parts.
constexpr std::uint64_t kAddresses = 0xFFFF'A000'0000'0000;
constexpr std::uint64_t kSpacing = 0x100;

constexpr std::uint64_t kProcesses = 50;
constexpr std::uint64_t kModules = 80;   // Of each process,
constexpr std::uint64_t kDrivers = 200;  // and of the kernel.
constexpr std::uint64_t kUserCode = 0x7FF6'0000'0000;
constexpr std::uint64_t kKernelCode = 0xFFFF'F800'0000'0000;
constexpr std::uint64_t kModuleBytes = 0x100000;
constexpr std::uint64_t kStackPairs = 2;  // Of kCycle: user parts, each of one of the first reads.
// A match id comes again after this many: 10 s at the default rate, past the reorder window.
constexpr std::size_t kMatches = 65536;

[[nodiscard]] std::uint32_t Pid(std::uint64_t process) noexcept {
  return static_cast<std::uint32_t>(4 * (1 + process));
}

}  // namespace

Records::Records() {
  constexpr std::size_t kDirectories = 100;
  for (std::size_t i = 0; i < kFiles; ++i) {
    std::vector<std::byte>& path = paths_.emplace_back();
    for (const char c : std::format(R"(\Device\HarddiskVolume9\mock\directory{}\file{}.txt)",
                                    i % kDirectories, i)) {
      path.push_back(static_cast<std::byte>(c));
      path.push_back(std::byte{0});
    }
  }
  stacks_.resize(kStacks);
  std::uint64_t mixed = 1;
  for (std::array<std::uint64_t, kFrames>& stack : stacks_) {
    for (std::size_t i = 0; i < kFrames; ++i) {
      mixed = MixBits(mixed + 1);
      const std::uint64_t offset = (mixed >> 32U) % kModuleBytes;
      stack.at(i) = i < kKernelFrames ? kKernelCode + ((mixed % kDrivers) * kModuleBytes) + offset
                                      : kUserCode + ((mixed % kModules) * kModuleBytes) + offset;
    }
  }
  kernel_parts_.resize(kMatches);
  user_parts_.resize(kMatches);
  for (std::size_t i = 0; i < kMatches; ++i) {
    const std::span<const std::uint64_t> stack(stacks_.at(i % kStacks));
    kernel_parts_.at(i).front() = i + 1;
    user_parts_.at(i).front() = i + 1;
    std::ranges::copy(stack.first(kKernelFrames),
                      std::span(kernel_parts_.at(i)).subspan(1).begin());
    std::ranges::copy(stack.last(kKernelFrames), std::span(user_parts_.at(i)).subspan(1).begin());
  }
}

std::uint64_t Records::Images() noexcept { return kDrivers + (kProcesses * kModules); }

Draft Records::Image(std::uint64_t number) const {
  const bool driver = number < kDrivers;
  const std::uint64_t user = driver ? 0 : number - kDrivers;
  Draft draft;
  draft.record.source = Source::kProcess;
  draft.record.operation = Operation::kImageLoad;
  draft.record.pid = Pid(user / kModules);
  draft.record.key = driver ? kKernelCode + (number * kModuleBytes)
                            : kUserCode + ((user % kModules) * kModuleBytes);
  draft.record.value = kModuleBytes;
  draft.parts.at(PartIndex(Part::kName)) = paths_.at(number % kFiles);
  return draft;
}

bool Records::IsManifest(std::uint64_t number) noexcept { return number % kCycle < kManifestShare; }

Draft Records::Make(std::uint64_t number) const {
  constexpr std::uint64_t kThreads = 400;
  constexpr std::uint64_t kIrps = 1000;
  constexpr std::uint64_t kPerFile = 8;  // Four operations and their completions.
  const std::uint64_t place = number % kCycle;
  const std::uint64_t cycle = number / kCycle;
  Draft draft;
  RawRecord& record = draft.record;
  record.pid = Pid(number % kProcesses);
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
    if (place % kPerFile == 2 && place / kPerFile < kStackPairs) {
      AddStackPart(draft, kernel_parts_, (cycle * kStackPairs) + (place / kPerFile));
    } else {
      AddStack(draft, number);
    }
    return draft;
  }
  if (place >= kOperationShare && place < kManifestShare) {
    record.source = Source::kEventTracing;
    record.operation = Operation::kUserStack;
    AddStackPart(draft, user_parts_, (cycle * kStackPairs) + (place - kOperationShare));
    return draft;
  }
  if (place < kOperationShare) {
    record.source = Source::kRegistry;
    record.operation = Operation::kRegOpenKey;
    record.flags = record_flag::kHasStatus;
    record.object = kAddresses + (number % kFiles);
    draft.parts.at(PartIndex(Part::kName)) = paths_.at((cycle + place) % kFiles);
    AddStack(draft, number);
    return draft;
  }
  record.source = Source::kKernelFile;
  record.object = kAddresses + ((kFiles + (cycle % kFiles)) * kSpacing);
  record.key = kAddresses + (((2 * kFiles) + (cycle % kFiles)) * kSpacing);
  record.irp = kAddresses + ((number % kIrps) * kSpacing);
  record.operation = place % 4 == 0 ? Operation::kFilterOperation : Operation::kKernelFileOperation;
  record.info = irp_major::kDeviceControl;
  return draft;
}

void Records::AddStackPart(Draft& draft, const std::vector<StackPart>& parts,
                           std::uint64_t number) {
  draft.record.flags = static_cast<std::uint8_t>(draft.record.flags | record_flag::kStackMatch);
  draft.parts.at(PartIndex(Part::kStack)) = std::as_bytes(std::span(parts.at(number % kMatches)));
}

void Records::AddStack(Draft& draft, std::uint64_t number) const {
  draft.parts.at(PartIndex(Part::kStack)) =
      std::as_bytes(std::span(stacks_.at(MixBits(number) % kStacks)));
}

}  // namespace qi::capture::bench
