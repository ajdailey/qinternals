// A Merger over synthetic records for its tests. One time unit is a millisecond.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "merger.h"
#include "qi/capture/event.h"
#include "qi/capture/event_store.h"
#include "qi/capture/known_process.h"
#include "qi/capture/open_objects.h"
#include "qi/capture/raw_record.h"
#include "qi/capture/record_channel.h"
#include "qi/common/process_key.h"

namespace qi::capture::test {

inline constexpr std::uint32_t kPid = 4000;
inline constexpr std::uint32_t kTid = 4004;
inline constexpr std::uint64_t kIrp = 0xFFFF'A000'0000'1000;
inline constexpr std::uint64_t kObject = 0xFFFF'A000'0000'2000;
inline constexpr std::uint64_t kKey = 0xFFFF'A000'0000'3000;
inline constexpr std::uint64_t kUserAddress = 0x7FF6'0000'1000;
inline constexpr std::uint32_t kNotFound = 0xC0000034;
inline constexpr std::int64_t kWindow = 2000;
// Times of the records, as kT + 1.
inline constexpr std::int64_t kT = 1000;
inline constexpr std::int64_t kStep = 10;

// A record with the text and stack of its parts.
struct Rec {
  Channel channel = Channel::kManifest;
  RawRecord record{};
  std::wstring name{};
  std::wstring detail{};
  std::vector<std::uint64_t> stack{};
  std::uint64_t stack_match = 0;
};

[[nodiscard]] inline Rec Make(Operation operation, Source source, std::int64_t time) {
  Rec made;
  made.channel = source >= Source::kKernelFile ? Channel::kKernel : Channel::kManifest;
  made.record.operation = operation;
  made.record.source = source;
  made.record.time = time;
  made.record.pid = kPid;
  made.record.tid = kTid;
  return made;
}

struct FileIds {
  std::uint64_t irp = kIrp;
  std::uint64_t object = kObject;
  std::uint64_t key = kKey;
};

[[nodiscard]] inline Rec FileOp(Operation operation, std::int64_t time, const FileIds& ids = {}) {
  Rec made = Make(operation, Source::kFile, time);
  made.record.irp = ids.irp;
  made.record.object = ids.object;
  made.record.key = ids.key;
  return made;
}

[[nodiscard]] inline Rec FileCreate(std::int64_t time, std::wstring path, const FileIds& ids = {}) {
  Rec made = FileOp(Operation::kFileCreate, time, ids);
  made.name = std::move(path);
  return made;
}

struct Completion {
  std::uint32_t status = 0;
  std::uint64_t information = 0;
  std::uint64_t irp = kIrp;
};

[[nodiscard]] inline Rec FileEnd(std::int64_t time, const Completion& end = {}) {
  Rec made = Make(Operation::kFileOperationEnd, Source::kFile, time);
  made.record.irp = end.irp;
  made.record.status = end.status;
  made.record.flags = record_flag::kHasStatus;
  made.record.value = end.information;
  return made;
}

struct OpenedKey {
  std::uint64_t object = 0;
  std::uint32_t status = 0;
};

[[nodiscard]] inline Rec RegistryOp(Operation operation, std::int64_t time, const OpenedKey& key) {
  Rec made = Make(operation, Source::kRegistry, time);
  made.record.object = key.object;
  made.record.status = key.status;
  made.record.flags = record_flag::kHasStatus;
  return made;
}

[[nodiscard]] inline Rec ProcessStart(std::int64_t time, const ProcessKey& who,
                                      std::wstring image) {
  Rec made = Make(Operation::kProcessStart, Source::kProcess, time);
  made.record.pid = who.pid;
  made.record.info2 = kPid;
  made.record.value = who.create_time;
  made.name = std::move(image);
  return made;
}

[[nodiscard]] inline Rec KernelProcess(Operation operation, std::int64_t time,
                                       const ProcessKey& who, std::wstring image,
                                       std::wstring command_line) {
  Rec made = Make(operation, Source::kKernelProcess, time);
  made.record.pid = who.pid;
  made.record.info2 = kPid;
  made.record.flags = record_flag::kAnsiName;
  made.name = std::move(image);
  made.detail = std::move(command_line);
  return made;
}

[[nodiscard]] inline Rec ProcessStop(std::int64_t time, const ProcessKey& who) {
  Rec made = Make(Operation::kProcessStop, Source::kProcess, time);
  made.record.pid = who.pid;
  return made;
}

// A stored row with its names read out.
struct Row {
  StoredEvent event;
  ProcessRow process;
  std::wstring image;
  std::wstring command_line;
  std::wstring path;
  std::wstring detail;
  std::vector<std::uint64_t> stack;
  std::vector<std::wstring> modules;  // One per frame; empty for an unknown module.

  [[nodiscard]] bool Has(std::uint8_t flag) const { return (event.flags & flag) != 0; }
};

[[nodiscard]] inline std::vector<Row> RowsOf(const EventStore& store) {
  std::vector<Row> rows;
  const StoreView view = store.View();
  for (std::uint64_t number = view.first(); number < view.end(); ++number) {
    const std::optional<EventRow> stored = view.At(number);
    if (!stored) {
      break;
    }
    Row row;
    row.event = stored->event();
    row.process = stored->Process();
    row.image = stored->Text(row.process.image);
    row.command_line = stored->Text(row.process.command_line);
    row.path = stored->Path();
    row.detail = stored->Detail();
    for (const FrameRow& frame : stored->Frames()) {
      row.stack.push_back(frame.address);
      const std::optional<ModuleRow> module = stored->Module(frame.module);
      row.modules.emplace_back(module ? stored->Text(module->path) : std::wstring_view());
    }
    rows.push_back(std::move(row));
  }
  return rows;
}

inline constexpr unsigned kCharByteBits = 8;
inline constexpr unsigned kCharByteMask = 0xFF;

[[nodiscard]] inline std::vector<std::byte> Utf16(const std::wstring& text) {
  std::vector<std::byte> bytes;
  for (const wchar_t c : text) {
    const auto unit = static_cast<unsigned>(c);
    bytes.push_back(static_cast<std::byte>(unit & kCharByteMask));
    bytes.push_back(static_cast<std::byte>((unit >> kCharByteBits) & kCharByteMask));
  }
  return bytes;
}

[[nodiscard]] inline std::vector<std::byte> NameBytes(const Rec& rec) {
  if ((rec.record.flags & record_flag::kAnsiName) == 0) {
    return Utf16(rec.name);
  }
  std::vector<std::byte> bytes;
  for (const wchar_t c : rec.name) {
    bytes.push_back(static_cast<std::byte>(static_cast<unsigned>(c) & kCharByteMask));
  }
  return bytes;
}

// Pushes `rec` into `channel` as a consumer's decoder does. Network records keep their addresses in
// `name` and `detail`, one character a byte.
inline void Push(RecordChannel& channel, const Rec& rec) {
  const std::vector<std::byte> name = NameBytes(rec);
  const std::vector<std::byte> detail = Utf16(rec.detail);
  std::vector<std::uint64_t> stack = rec.stack;
  Draft draft{.record = rec.record, .parts = {}};
  if (rec.stack_match != 0) {
    stack.insert(stack.begin(), rec.stack_match);
    draft.record.flags |= record_flag::kStackMatch;
  }
  draft.parts = {name, detail, std::as_bytes(std::span(stack))};
  channel.Push(draft);
}

[[nodiscard]] inline detail::MergeOptions MillisecondOptions() {
  constexpr std::int64_t kMilliseconds = 1000;
  detail::MergeOptions options;
  options.frequency = kMilliseconds;
  return options;
}

class MergeRig {
 public:
  explicit MergeRig(const detail::MergeOptions& options = MillisecondOptions(),
                    const OpenObjects& open = {})
      : merger_(options, open, open.processes, store_) {}

  void Add(const Rec& rec, std::uint32_t dropped_before = 0) {
    RecordChannel& channel = rec.channel == Channel::kKernel ? kernel_ : manifest_;
    Push(channel, rec);
    static_cast<void>(channel.TryPop([&](const RawRecord& popped, const PartReader& parts) {
      RawRecord record = popped;
      record.dropped_before = dropped_before;
      merger_.Add(rec.channel, record, parts);
    }));
  }
  void AddAll(const std::vector<Rec>& recs) {
    for (const Rec& rec : recs) {
      Add(rec);
    }
  }
  // Stores everything held.
  std::vector<Row> Finish() {
    while (merger_.Flush(kFlushTurn)) {
    }
    return Rows();
  }
  [[nodiscard]] std::vector<Row> Rows() const { return RowsOf(store_); }
  [[nodiscard]] detail::Merger& merger() { return merger_; }
  [[nodiscard]] EventStore& store() { return store_; }

 private:
  static constexpr std::size_t kFlushTurn = 1024;
  static constexpr ChannelLimits kLimits{
      .records = 16, .bytes = std::size_t{1} << 20, .max_record_bytes = std::size_t{1} << 18};
  RecordChannel manifest_{kLimits};
  RecordChannel kernel_{kLimits};
  EventStore store_{StoreLimits{}};
  detail::Merger merger_;
};

// The rows of `recs` arriving as given and in reverse, which must agree.
[[nodiscard]] inline std::vector<Row> BothOrders(std::vector<Rec> recs) {
  MergeRig forward;
  forward.AddAll(recs);
  std::vector<Row> rows = forward.Finish();
  std::ranges::reverse(recs);
  MergeRig backward;
  backward.AddAll(recs);
  const std::vector<Row> reversed = backward.Finish();
  EXPECT_EQ(rows.size(), reversed.size());
  for (std::size_t i = 0; i < std::min(rows.size(), reversed.size()); ++i) {
    EXPECT_EQ(rows.at(i).event.kind, reversed.at(i).event.kind) << i;
    EXPECT_EQ(rows.at(i).path, reversed.at(i).path) << i;
    EXPECT_EQ(rows.at(i).event.flags, reversed.at(i).event.flags) << i;
    EXPECT_EQ(rows.at(i).process.create_time, reversed.at(i).process.create_time) << i;
    EXPECT_EQ(rows.at(i).command_line, reversed.at(i).command_line) << i;
  }
  return rows;
}

}  // namespace qi::capture::test
