#include "qic_records.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "byte_fields.h"
#include "qi/capture/capture_file.h"
#include "qi/capture/event.h"
#include "qi/capture/losses.h"
#include "qi/common/one_line.h"
#include "qic_format.h"

namespace qi::capture::detail {
namespace {

// Sets `to` from a field that is 0 or 1.
[[nodiscard]] bool TakeFlag(ByteReader& from, bool& to) {
  const auto value = from.Take<std::uint32_t>();
  to = value == 1;
  return value <= 1;
}

// Sets `to` from a field that is at most `last`.
template <typename Enum>
[[nodiscard]] bool TakeEnum(ByteReader& from, Enum last, Enum& to) {
  const auto value = from.Take<std::uint32_t>();
  if (value > static_cast<std::uint32_t>(last)) {
    return false;
  }
  to = static_cast<Enum>(value);
  return true;
}

// Every counter of `losses`, in file order.
template <typename Counts, typename Each>
void ForEachLoss(Counts& losses, const Each& each) {
  each(losses.dropped);
  each(losses.gaps);
  each(losses.decode_failed);
  each(losses.oversized);
  each(losses.decoder_threw);
  each(losses.events_lost);
  each(losses.buffers_lost);
}

[[nodiscard]] std::wstring_view Reason(const std::wstring& text) {
  return std::wstring_view(text).substr(0, kMostReasonUnits);
}

}  // namespace

void PutRow(const StoredEvent& row, ByteWriter& to) {
  to.Put(row.time);
  to.Put(row.duration);
  to.Put(row.value);
  to.Put(row.value2);
  to.Put(row.process);
  to.Put(row.tid);
  to.Put(row.path);
  to.Put(row.detail);
  to.Put(row.status);
  to.Put(row.size);
  to.Put(row.info);
  to.Put(row.info2);
  to.Put(row.frames);
  to.Put(static_cast<std::uint8_t>(row.kind));
  to.Put(row.flags);
}

bool TakeRow(ByteReader& from, StoredEvent& row) {
  row.time = from.Take<std::int64_t>();
  row.duration = from.Take<std::int64_t>();
  row.value = from.Take<std::uint64_t>();
  row.value2 = from.Take<std::uint64_t>();
  row.process = from.Take<std::uint32_t>();
  row.tid = from.Take<std::uint32_t>();
  row.path = from.Take<std::uint32_t>();
  row.detail = from.Take<std::uint32_t>();
  row.status = from.Take<std::uint32_t>();
  row.size = from.Take<std::uint32_t>();
  row.info = from.Take<std::uint32_t>();
  row.info2 = from.Take<std::uint32_t>();
  row.frames = from.Take<std::uint16_t>();
  const auto kind = from.Take<std::uint8_t>();
  row.flags = from.Take<std::uint8_t>();
  if (kind >= kEventKinds) {
    return false;
  }
  row.kind = static_cast<EventKind>(kind);
  return true;
}

void PutFrame(const FrameRow& row, ByteWriter& to) {
  to.Put(row.address);
  to.Put(row.module);
}

FrameRow TakeFrame(ByteReader& from) {
  FrameRow row;
  row.address = from.Take<std::uint64_t>();
  row.module = from.Take<std::uint32_t>();
  return row;
}

void PutModule(const ModuleRow& row, ByteWriter& to) {
  to.Put(row.base);
  to.Put(row.size);
  to.Put(row.path);
}

ModuleRow TakeModule(ByteReader& from) {
  ModuleRow row;
  row.base = from.Take<std::uint64_t>();
  row.size = from.Take<std::uint64_t>();
  row.path = from.Take<std::uint32_t>();
  return row;
}

void PutProcess(const ProcessRow& row, ByteWriter& to) {
  to.Put(row.create_time);
  to.Put(row.pid);
  to.Put(row.parent_pid);
  to.Put(row.image);
  to.Put(row.command_line);
}

ProcessRow TakeProcess(ByteReader& from) {
  ProcessRow row;
  row.create_time = from.Take<std::uint64_t>();
  row.pid = from.Take<std::uint32_t>();
  row.parent_pid = from.Take<std::uint32_t>();
  row.image = from.Take<std::uint32_t>();
  row.command_line = from.Take<std::uint32_t>();
  return row;
}

void PutHeader(const CaptureFacts& facts, ByteWriter& to) {
  to.PutBytes(std::as_bytes(std::span(kQicMagic)));
  to.Put(kQicVersion);
  to.Put(static_cast<std::uint32_t>(kHeaderBytes));
  for (const std::uint32_t part : facts.writer) {
    to.Put(part);
  }
  to.Put(facts.windows.major);
  to.Put(facts.windows.minor);
  to.Put(facts.windows.build);
  to.Put(static_cast<std::uint32_t>(facts.architecture));
  to.Put(facts.offset_minutes);
  to.Put(facts.clock.frequency);
  to.Put(facts.clock.counter);
  to.Put(facts.clock.system_time);
  to.Put(static_cast<std::uint32_t>(facts.stacks ? 1 : 0));
  to.Put(static_cast<std::uint32_t>(facts.filter));
  to.Put(facts.buffer_kib);
  to.Put(facts.minimum_buffers);
  to.Put(facts.maximum_buffers);
  to.Put(facts.flush_seconds);
}

bool TakeHeader(ByteReader& from, CaptureFacts& facts) {
  for (std::uint32_t& part : facts.writer) {
    part = from.Take<std::uint32_t>();
  }
  facts.windows.major = from.Take<std::uint32_t>();
  facts.windows.minor = from.Take<std::uint32_t>();
  facts.windows.build = from.Take<std::uint32_t>();
  bool fits = TakeEnum(from, CaptureArchitecture::kArm64, facts.architecture);
  facts.offset_minutes = from.Take<std::int32_t>();
  facts.clock.frequency = from.Take<std::int64_t>();
  facts.clock.counter = from.Take<std::int64_t>();
  facts.clock.system_time = from.Take<std::uint64_t>();
  fits = TakeFlag(from, facts.stacks) && fits;
  fits = TakeEnum(from, FilterOperations::kUnavailable, facts.filter) && fits;
  facts.buffer_kib = from.Take<std::uint32_t>();
  facts.minimum_buffers = from.Take<std::uint32_t>();
  facts.maximum_buffers = from.Take<std::uint32_t>();
  facts.flush_seconds = from.Take<std::uint32_t>();
  // The index has checked the header's size.
  return fits && ClockFits(facts.clock, facts.offset_minutes);
}

void PutCounts(const RowCounts& rows, const CaptureFacts& facts, ByteWriter& to) {
  to.Put(rows.first);
  to.Put(rows.rows);
  to.Put(rows.discarded);
  ForEachLoss(facts.losses, [&to](std::uint64_t count) { to.Put(std::min(count, kMostLosses)); });
  to.Put(std::min(facts.elapsed_ms, kMostElapsed));
  to.Put(static_cast<std::uint32_t>(facts.complete ? 1 : 0));
  to.Put(static_cast<std::uint32_t>(facts.ended ? 1 : 0));
  to.PutText(Reason(facts.reason));
  to.PutText(Reason(facts.filter_reason));
}

bool TakeCounts(ByteReader& from, RowCounts& rows, CaptureFacts& facts) {
  rows.first = from.Take<std::uint64_t>();
  rows.rows = from.Take<std::uint64_t>();
  rows.discarded = from.Take<std::uint64_t>();
  bool fits = rows.first <= kMostRowNumber && rows.discarded <= rows.first;
  ForEachLoss(facts.losses, [&from, &fits](std::uint64_t& count) {
    count = from.Take<std::uint64_t>();
    fits = count <= kMostLosses && fits;
  });
  facts.elapsed_ms = from.Take<std::uint64_t>();
  fits = facts.elapsed_ms <= kMostElapsed && fits;
  fits = TakeFlag(from, facts.complete) && fits;
  fits = TakeFlag(from, facts.ended) && fits;
  for (std::wstring* reason : {&facts.reason, &facts.filter_reason}) {
    from.TakeText(kMostReasonUnits, *reason);
    *reason = OneLine(std::move(*reason));  // For a console, and the file's author chose it.
  }
  return fits && from.AtEnd();
}

void PutNames(const PathNames& names, ByteWriter& to) {
  to.Put(static_cast<std::uint32_t>(names.drives.size()));
  for (const DriveName& drive : names.drives) {
    to.Put(static_cast<std::uint16_t>(drive.letter));
    to.PutText(drive.device);
  }
  to.PutText(names.windows_directory);
  to.PutText(names.user_sid);
}

bool TakeNames(ByteReader& from, PathNames& names) {
  const std::size_t drives = from.Take<std::uint32_t>();
  if (drives > kMostDrives) {
    return false;
  }
  for (std::size_t i = 0; i < drives; ++i) {
    DriveName& drive = names.drives.emplace_back();
    drive.letter = static_cast<wchar_t>(from.Take<std::uint16_t>());
    from.TakeText(kMostDeviceUnits, drive.device);
    if (drive.letter < L'A' || drive.letter > L'Z') {
      return false;
    }
  }
  from.TakeText(kMostFolderUnits, names.windows_directory);
  from.TakeText(kMostSidUnits, names.user_sid);
  return from.AtEnd();
}

void PutIndexEntry(const IndexEntry& entry, ByteWriter& to) {
  to.Put(static_cast<std::uint32_t>(entry.kind));
  to.Put(static_cast<std::uint32_t>(entry.coding));
  to.Put(entry.segment);
  to.Put(entry.count);
  to.Put(entry.offset);
  to.Put(entry.stored);
  to.Put(entry.length);
  to.PutBytes(entry.digest);
}

bool TakeIndexEntry(ByteReader& from, IndexEntry& entry) {
  const auto kind = from.Take<std::uint32_t>();
  const bool coded = TakeEnum(from, SectionCoding::kCompressed, entry.coding);
  entry.segment = from.Take<std::uint32_t>();
  entry.count = from.Take<std::uint32_t>();
  entry.offset = from.Take<std::uint64_t>();
  entry.stored = from.Take<std::uint32_t>();
  entry.length = from.Take<std::uint32_t>();
  std::ranges::copy(from.TakeBytes(entry.digest.size()), entry.digest.begin());
  if (!coded || !from.ok() || kind < static_cast<std::uint32_t>(SectionKind::kHeader) ||
      kind > static_cast<std::uint32_t>(SectionKind::kNames)) {
    return false;
  }
  entry.kind = static_cast<SectionKind>(kind);
  return true;
}

}  // namespace qi::capture::detail
