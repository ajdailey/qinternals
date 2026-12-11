// The system information decoders over replies built in memory: chained process entries, every
// out-of-bounds case, and the processor and I/O replies.

#include "layouts/system_information.h"

#include <gtest/gtest.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "qi/test_support/result_value.h"

namespace qi::native::layouts {
namespace {

using test_support::ValueOf;

// SYSTEM_PROCESS_INFORMATION fields winternl.h declares, x64 offsets.
constexpr std::size_t kThreads = 0x04;
constexpr std::size_t kImageName = 0x38;
constexpr std::size_t kImageNameBuffer = kImageName + 8;
constexpr std::size_t kBasePriority = 0x48;
constexpr std::size_t kPid = 0x50;
constexpr std::size_t kHandles = 0x60;
constexpr std::size_t kSession = 0x64;
constexpr std::size_t kVirtualSize = 0x78;
constexpr std::size_t kWorkingSet = 0x90;
constexpr std::size_t kPagefile = 0xB8;
// SYSTEM_THREAD_INFORMATION.
constexpr std::size_t kThreadProcess = 0x28;
constexpr std::size_t kThreadState = 0x44;
constexpr std::size_t kWaitReason = 0x48;
constexpr std::uint32_t kErrorInvalidData = 13;
constexpr std::uint32_t kBuild = 26300;
constexpr std::uint32_t kBeforeRows = 19040;

constexpr std::uint32_t kMockPid = 1234;
constexpr std::uint32_t kMockParent = 4;
constexpr std::uint64_t kMockCreate = 133000000000000000ULL;
constexpr std::uint32_t kMockThreads = 7;
constexpr std::uint32_t kMockHandles = 99;
constexpr std::uint32_t kMockSession = 1;
constexpr std::int32_t kMockPriority = 8;
constexpr std::uint64_t kMockVirtual = 0x10000000;
constexpr std::uint64_t kMockWorkingSet = 0x200000;
constexpr std::uint64_t kMockPagefile = 0x100000;
constexpr std::uint64_t kMockIo = 1000;
constexpr std::size_t kIoCounters = 6;

template <typename T>
void Put(std::vector<std::byte>& bytes, std::size_t offset, T value) {
  std::memcpy(&bytes.at(offset), &value, sizeof(T));
}

// The 64-bit row; RowsCoverSupportedBuildsOnly fails when there is none.
[[nodiscard]] SystemProcessOffsets Offsets() {
  const auto* row = FindRow(SystemProcessRows(), kBuild, ProcessWidth::k64);
  return row != nullptr ? row->offsets : SystemProcessOffsets{};
}

// `count` chained entries, each followed by its name, in one buffer. Entry i has PID
// kMockPid + 4 * i and the name "mock<i>.exe".
[[nodiscard]] std::vector<std::byte> ProcessReply(std::size_t count) {
  const SystemProcessOffsets offsets = Offsets();
  constexpr std::size_t kNameBytes = 32;
  const std::size_t stride = kSystemProcessEntrySize + kNameBytes;
  std::vector<std::byte> bytes(stride * count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t at = i * stride;
    const std::wstring name = L"mock" + std::to_wstring(i) + L".exe";
    const std::size_t name_at = at + kSystemProcessEntrySize;
    for (std::size_t c = 0; c < name.size(); ++c) {
      Put(bytes, name_at + (c * 2), static_cast<std::uint16_t>(name.at(c)));
    }
    Put(bytes, at, static_cast<std::uint32_t>(i + 1 < count ? stride : 0));
    Put(bytes, at + kThreads, kMockThreads);
    Put(bytes, at + kImageName, static_cast<std::uint16_t>(name.size() * 2));
    Put(bytes, at + kImageName + 2, static_cast<std::uint16_t>(kNameBytes));
    Put(bytes, at + kImageNameBuffer, std::bit_cast<std::uint64_t>(&bytes.at(name_at)));
    Put(bytes, at + kBasePriority, kMockPriority);
    Put(bytes, at + kPid, std::uint64_t{kMockPid + (4 * i)});
    Put(bytes, at + offsets.parent_pid, std::uint64_t{kMockParent});
    Put(bytes, at + kHandles, kMockHandles);
    Put(bytes, at + kSession, kMockSession);
    Put(bytes, at + kVirtualSize, kMockVirtual);
    Put(bytes, at + kWorkingSet, kMockWorkingSet);
    Put(bytes, at + kPagefile, kMockPagefile);
    Put(bytes, at + offsets.create_time, kMockCreate + i);
    for (std::size_t counter = 0; counter < kIoCounters; ++counter) {
      Put(bytes, at + offsets.io + (counter * sizeof(std::uint64_t)), kMockIo + counter);
    }
  }
  return bytes;
}

TEST(SystemInformationTest, RowsCoverSupportedBuildsOnly) {
  EXPECT_NE(FindRow(SystemProcessRows(), kBuild, ProcessWidth::k64), nullptr);
  EXPECT_NE(FindRow(ProcessorPerformanceRows(), kBuild, ProcessWidth::k64), nullptr);
  EXPECT_NE(FindRow(InterruptRows(), kBuild, ProcessWidth::k64), nullptr);
  EXPECT_NE(FindRow(SystemPerformanceRows(), kBuild, ProcessWidth::k64), nullptr);
  EXPECT_EQ(FindRow(SystemProcessRows(), kBeforeRows, ProcessWidth::k64), nullptr);
  EXPECT_EQ(FindRow(SystemProcessRows(), kBuild, ProcessWidth::kWow64), nullptr);
}

TEST(SystemInformationTest, DecodesChainedProcessEntries) {
  const std::vector<std::byte> reply = ProcessReply(3);
  const Result<std::vector<SystemProcessRecord>> records = DecodeSystemProcesses(reply, Offsets());
  ASSERT_TRUE(records);
  ASSERT_EQ(records->size(), 3U);
  const SystemProcessRecord& second = records->at(1);
  EXPECT_EQ(second.pid, kMockPid + 4);
  EXPECT_EQ(second.parent_pid, kMockParent);
  EXPECT_EQ(second.create_time, kMockCreate + 1);
  EXPECT_EQ(second.name, L"mock1.exe");
  EXPECT_EQ(second.thread_count, kMockThreads);
  EXPECT_EQ(second.handle_count, kMockHandles);
  EXPECT_EQ(second.session_id, kMockSession);
  EXPECT_EQ(second.base_priority, kMockPriority);
  EXPECT_EQ(second.virtual_size, kMockVirtual);
  EXPECT_EQ(second.working_set, kMockWorkingSet);
  EXPECT_EQ(second.private_bytes, kMockPagefile);
  EXPECT_EQ(second.io.read_operations, kMockIo);
  EXPECT_EQ(second.io.other_bytes, kMockIo + 5);
}

// One field of a thread record and the value it gets.
struct ThreadField {
  std::size_t offset;
  std::uint32_t value;
};

// Two entries with `threads` thread records each, the first record of the second entry changed by
// `field`; returns the second entry's `suspended`.
[[nodiscard]] std::optional<bool> SuspendedWith(std::uint32_t threads, const ThreadField& field) {
  constexpr std::size_t kStride = kSystemProcessEntrySize + (2 * kSystemThreadSize);
  std::vector<std::byte> bytes(2 * kStride);
  for (std::size_t i = 0; i < 2; ++i) {
    const std::size_t at = i * kStride;
    Put(bytes, at, static_cast<std::uint32_t>(i == 0 ? kStride : 0));
    Put(bytes, at + kThreads, threads);
    Put(bytes, at + kPid, std::uint64_t{kMockPid + (4 * i)});
    for (std::size_t thread = 0; thread < 2; ++thread) {
      const std::size_t record = at + kSystemProcessEntrySize + (thread * kSystemThreadSize);
      Put(bytes, record + kThreadProcess, std::uint64_t{kMockPid + (4 * i)});
      Put(bytes, record + kThreadState, kThreadStateWaiting);
      Put(bytes, record + kWaitReason, kWaitReasonSuspended);
    }
  }
  Put(bytes, kStride + kSystemProcessEntrySize + field.offset, field.value);
  const Result<std::vector<SystemProcessRecord>> records = DecodeSystemProcesses(bytes, Offsets());
  if (!records || records->size() != 2) {
    ADD_FAILURE() << "the reply was refused";
    return std::nullopt;
  }
  EXPECT_EQ(records->at(0).suspended, records->at(0).thread_count == 2 ? std::optional<bool>(true)
                                                                       : records->at(1).suspended);
  return records->at(1).suspended;
}

TEST(SystemInformationTest, AProcessIsSuspendedWhenEveryThreadIs) {
  EXPECT_EQ(SuspendedWith(2, {.offset = kWaitReason, .value = kWaitReasonSuspended}), true);
  EXPECT_EQ(SuspendedWith(2, {.offset = kWaitReason, .value = kWaitReasonSuspended + 1}), false)
      << "another wait";
  EXPECT_EQ(SuspendedWith(2, {.offset = kThreadState, .value = kThreadStateWaiting - 1}), false)
      << "not waiting";
  EXPECT_EQ(SuspendedWith(2, {.offset = kThreadProcess, .value = kMockPid}), std::nullopt)
      << "another process's thread";
  EXPECT_EQ(SuspendedWith(0, {.offset = kWaitReason, .value = kWaitReasonSuspended}), false)
      << "no thread";
  EXPECT_EQ(SuspendedWith(3, {.offset = kWaitReason, .value = kWaitReasonSuspended}), std::nullopt)
      << "more records than the entry holds";
}

TEST(SystemInformationTest, RefusesEveryOutOfBoundsEntry) {
  const SystemProcessOffsets offsets = Offsets();
  const auto refused = [&offsets](const std::vector<std::byte>& reply, const char* what) {
    const Result<std::vector<SystemProcessRecord>> records = DecodeSystemProcesses(reply, offsets);
    ASSERT_FALSE(records) << what;
    EXPECT_EQ(records.error().code(), kErrorInvalidData) << what;
  };
  std::vector<std::byte> truncated = ProcessReply(1);
  truncated.resize(kSystemProcessEntrySize - 1);
  refused(truncated, "entry cut short");
  refused({}, "empty reply");

  std::vector<std::byte> outside = ProcessReply(1);
  constexpr std::uint64_t kOutsideAddress = 0x1000;
  Put(outside, kImageNameBuffer, kOutsideAddress);
  refused(outside, "name outside the buffer");

  std::vector<std::byte> past = ProcessReply(2);
  Put(past, 0, static_cast<std::uint32_t>(past.size()));
  refused(past, "next entry past the end");

  // A parent PID past 32 bits: refused with the field named.
  std::vector<std::byte> wide = ProcessReply(1);
  constexpr std::uint64_t kWidePid = std::uint64_t{1} << 32U;
  Put(wide, offsets.parent_pid, kWidePid);
  const Result<std::vector<SystemProcessRecord>> wide_parent = DecodeSystemProcesses(wide, offsets);
  ASSERT_FALSE(wide_parent);
  EXPECT_NE(wide_parent.error().operation().find(L"InheritedFromUniqueProcessId"),
            std::wstring::npos);

  std::vector<std::byte> unaligned = ProcessReply(2);
  Put(unaligned, 0, static_cast<std::uint32_t>(kSystemProcessEntrySize + 4));
  refused(unaligned, "next entry not 8-byte aligned");

  std::vector<std::byte> overlapping = ProcessReply(2);
  constexpr std::uint32_t kInsideThisEntry = 8;
  Put(overlapping, 0, kInsideThisEntry);
  refused(overlapping, "next entry inside this one");

  // Every prefix: a decode error or the entries that fit, never a read past the prefix.
  const std::vector<std::byte> whole = ProcessReply(2);
  for (std::size_t size = 0; size < whole.size(); ++size) {
    std::vector<std::byte> prefix(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
    // The name pointers still address `whole`; they are outside `prefix` and must be refused.
    const Result<std::vector<SystemProcessRecord>> records = DecodeSystemProcesses(prefix, offsets);
    EXPECT_FALSE(records) << size;
  }
}

TEST(SystemInformationTest, DecodesProcessorAndIoReplies) {
  const auto* performance = FindRow(ProcessorPerformanceRows(), kBuild, ProcessWidth::k64);
  const auto* interrupts = FindRow(InterruptRows(), kBuild, ProcessWidth::k64);
  const auto* system = FindRow(SystemPerformanceRows(), kBuild, ProcessWidth::k64);
  ASSERT_TRUE(performance != nullptr && interrupts != nullptr && system != nullptr);
  constexpr std::size_t kProcessors = 2;
  constexpr std::uint64_t kKernel = 5000;
  constexpr std::uint64_t kDpc = 30;
  constexpr std::uint32_t kDpcCount = 77;
  std::vector<std::byte> times(kProcessorPerformanceEntrySize * kProcessors);
  std::vector<std::byte> counts(kInterruptEntrySize * kProcessors);
  for (std::size_t i = 0; i < kProcessors; ++i) {
    const std::size_t at = i * kProcessorPerformanceEntrySize;
    Put(times, at + sizeof(std::uint64_t), kKernel + i);  // KernelTime
    Put(times, at + performance->offsets.dpc_time, kDpc);
    Put(counts, (i * kInterruptEntrySize) + interrupts->offsets.dpc_count,
        static_cast<std::uint32_t>(kDpcCount + i));
  }
  const Result<std::vector<ProcessorCounters>> decoded =
      DecodeProcessorCounters({.performance = times, .interrupts = counts}, kProcessors,
                              performance->offsets, interrupts->offsets);
  ASSERT_TRUE(decoded);
  ASSERT_EQ(decoded->size(), kProcessors);
  EXPECT_EQ(decoded->at(1).kernel, kKernel + 1);
  EXPECT_EQ(decoded->at(1).dpc, kDpc);
  EXPECT_EQ(decoded->at(1).dpc_count, kDpcCount + 1);
  std::vector<std::byte> short_times(times.begin(), times.end() - 1);
  EXPECT_FALSE(DecodeProcessorCounters({.performance = short_times, .interrupts = counts},
                                       kProcessors, performance->offsets, interrupts->offsets));
  counts.resize(counts.size() - 1);
  EXPECT_FALSE(DecodeProcessorCounters({.performance = times, .interrupts = counts}, kProcessors,
                                       performance->offsets, interrupts->offsets));

  // Whole entries only: a grown entry (0x38 bytes on 1 to 5 processors divides to the same count)
  // or a remainder is refused.
  constexpr std::size_t kGrownEntry = 0x38;
  constexpr std::size_t kFewProcessors = 5;
  for (std::size_t n = 1; n <= kFewProcessors; ++n) {
    EXPECT_FALSE(ProcessorEntries(n * kGrownEntry, n * kInterruptEntrySize)) << n;
    EXPECT_EQ(
        ValueOf(ProcessorEntries(n * kProcessorPerformanceEntrySize, n * kInterruptEntrySize)), n);
  }
  EXPECT_FALSE(ProcessorEntries(0, 0));
  EXPECT_FALSE(ProcessorEntries(kProcessorPerformanceEntrySize, kInterruptEntrySize + 1));
  // Whole entries, but a different count in each reply.
  EXPECT_FALSE(ProcessorEntries(kProcessorPerformanceEntrySize, 2 * kInterruptEntrySize));

  std::vector<std::byte> io(system->offsets.minimum_size);
  constexpr std::uint64_t kRead = 4096;
  constexpr std::uint32_t kReads = 3;
  Put(io, system->offsets.read_bytes, kRead);
  Put(io, system->offsets.read_operations, kReads);
  const Result<IoCounters> counters = DecodeSystemIo(io, system->offsets);
  ASSERT_TRUE(counters);
  EXPECT_EQ(counters->read_bytes, kRead);
  EXPECT_EQ(counters->read_operations, kReads);
  io.resize(io.size() - 1);
  EXPECT_FALSE(DecodeSystemIo(io, system->offsets));
}

}  // namespace
}  // namespace qi::native::layouts
