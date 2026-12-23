// The Merger's file, view map and filter operations.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "merger.h"
#include "qi/capture/decoders.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kFirstFailure = 0x80000000;  // Warnings and errors.

[[nodiscard]] bool SetsInformation(Operation operation) noexcept {
  return operation == Operation::kFileSetInformation || operation == Operation::kFileSetDelete ||
         operation == Operation::kFileRename;
}

[[nodiscard]] bool IsPath(Operation operation) noexcept {
  return operation == Operation::kFileDeletePath || operation == Operation::kFileRenamePath ||
         operation == Operation::kFileSetLinkPath;
}

[[nodiscard]] EventKind KindOf(Operation operation) noexcept {
  switch (operation) {
    case Operation::kFileCreate:
      return EventKind::kFileCreate;
    case Operation::kFileCleanup:
      return EventKind::kFileCleanup;
    case Operation::kFileClose:
      return EventKind::kFileClose;
    case Operation::kFileRead:
      return EventKind::kFileRead;
    case Operation::kFileWrite:
      return EventKind::kFileWrite;
    case Operation::kFileSetDelete:
    case Operation::kFileDeletePath:
      return EventKind::kFileDelete;
    case Operation::kFileRename:
    case Operation::kFileRenamePath:
      return EventKind::kFileRename;
    case Operation::kFileSetLinkPath:
      return EventKind::kFileSetLink;
    case Operation::kFileDirEnum:
      return EventKind::kFileDirectory;
    case Operation::kFileDirNotify:
      return EventKind::kFileDirectoryNotify;
    case Operation::kFileFlush:
      return EventKind::kFileFlush;
    case Operation::kFileQueryInformation:
      return EventKind::kFileQueryInformation;
    case Operation::kFileFsctl:
      return EventKind::kFileControl;
    case Operation::kFileSetSecurity:
      return EventKind::kFileSetSecurity;
    case Operation::kFileQuerySecurity:
      return EventKind::kFileQuerySecurity;
    case Operation::kFileQueryEa:
      return EventKind::kFileQueryEa;
    case Operation::kFileSetEa:
      return EventKind::kFileSetEa;
    default:
      return EventKind::kFileSetInformation;
  }
}

[[nodiscard]] EventKind FilterKind(std::uint32_t major) noexcept {
  switch (major) {
    case irp_major::kQueryVolumeInformation:
      return EventKind::kVolumeQuery;
    case irp_major::kSetVolumeInformation:
      return EventKind::kVolumeSet;
    case irp_major::kDeviceControl:
      return EventKind::kDeviceControl;
    default:
      return EventKind::kInternalDeviceControl;
  }
}

}  // namespace

void Merger::JoinFile(HeldRecord& held, std::uint32_t slot, StoredEvent& row) {
  row.flags |= event_flag::kUnpaired;
  for (std::uint32_t at = held_.At(slot).next; at != kNoSlot; at = held_.At(at).next) {
    HeldRecord& after = held_.At(at);
    if (after.used) {
      continue;
    }
    const RawRecord& record = after.record;
    if (record.operation == Operation::kFileOperationEnd) {
      after.used = true;
      row.flags = static_cast<std::uint8_t>((row.flags & ~unsigned{event_flag::kUnpaired}) |
                                            event_flag::kHasStatus);
      row.status = record.status;
      row.duration = record.time - row.time;
      // What the completion adds: the bytes transferred, or how a create opened the file.
      const bool transfer = row.kind == EventKind::kFileRead || row.kind == EventKind::kFileWrite;
      (transfer ? row.value2 : row.value) = record.value;
      return;
    }
    const bool own_path = IsPath(record.operation) && !held.joined &&
                          SetsInformation(held.record.operation) &&
                          record.object == held.record.object;
    if (!own_path) {
      return;  // The IRP's next use: this one's completion was lost.
    }
    after.used = true;
    held.joined = std::make_unique<std::wstring>(Utf16Text(after.Bytes(Part::kDetail)));
    held.joined_from = record.operation;
  }
}

void Merger::OnPath(HeldRecord& held, std::uint32_t slot) {
  for (std::uint32_t at = held_.At(slot).next; at != kNoSlot; at = held_.At(at).next) {
    HeldRecord& after = held_.At(at);
    if (after.used) {
      continue;
    }
    if (SetsInformation(after.record.operation) && after.record.object == held.record.object &&
        !after.joined) {
      after.joined = std::make_unique<std::wstring>(Utf16Text(held.Bytes(Part::kDetail)));
      after.joined_from = held.record.operation;
      return;
    }
    break;
  }
  ++counters_.lone_paths;
}

void Merger::OnFile(HeldRecord& held, std::uint32_t slot) {
  const RawRecord& record = held.record;
  StoredEvent row = RowOf(held, KindOf(record.operation));
  if (record.irp != 0) {
    JoinFile(held, slot, row);
  } else {
    row.flags |= event_flag::kUnpaired;
  }
  counters_.unpaired += (row.flags & event_flag::kUnpaired) != 0 ? 1U : 0U;
  if (record.operation == Operation::kFileCreate) {
    OnFileCreate(held, row);
    return;
  }
  const EventNames::Found found = names_.File(record.object, record.key, !held.late);
  std::wstring detail;
  if (held.joined) {
    row.kind = KindOf(held.joined_from);
    detail =
        TargetPath(found.name ? std::wstring_view(*found.name) : std::wstring_view(), *held.joined);
  } else if (record.operation == Operation::kFileDirEnum ||
             record.operation == Operation::kFileDirNotify) {
    detail = Utf16Text(held.Bytes(Part::kName));
  }
  StoreNamed(held, row, found, detail);
  const bool succeeded = (row.flags & event_flag::kHasStatus) != 0 && row.status < kFirstFailure;
  if (record.operation == Operation::kFileClose) {
    names_.EraseFile(record.object, record.time);
  } else if (held.joined_from == Operation::kFileRenamePath && succeeded && !held.late) {
    names_.SetFile(record.object, record.key, std::move(detail), record.time);
  } else if (record.operation == Operation::kFileRename && !held.joined && succeeded) {
    // Renamed to a path no record gives: better no name than the old one.
    names_.EraseFile(record.object, record.time);
    names_.EraseFileKey(record.key, record.time);
  }
}

void Merger::OnFileCreate(const HeldRecord& held, StoredEvent row) {
  const RawRecord& record = held.record;
  std::wstring path = Utf16Text(held.Bytes(Part::kName));
  Store(held, row, processes_.At(record.pid, row.time), path);
  const bool failed = (row.flags & event_flag::kHasStatus) != 0 && row.status >= kFirstFailure;
  if (failed || held.late) {
    names_.EraseFile(record.object, record.time);
  } else {
    names_.SetFile(record.object, record.key, std::move(path), record.time);
  }
}

void Merger::OnMap(const HeldRecord& held) {
  const bool map = held.record.operation == Operation::kMapFile;
  StoredEvent row = RowOf(held, map ? EventKind::kFileMap : EventKind::kFileUnmap);
  row.info = 0;  // The opcode, which the kind tells.
  StoreNamed(held, row, names_.File(0, held.record.key, false));
}

void Merger::OnFilter(const HeldRecord& held) {
  const RawRecord& record = held.record;
  // Every attached filter reports the operation in turn, on the operation's thread. The routine
  // that began the pass comes again only with the next operation.
  FilterPass& pass = filter_passes_.at(MixBits(record.tid) % filter_passes_.size());
  const bool repeat = pass.tid == record.tid && pass.irp == record.irp &&
                      pass.object == record.object && pass.major == record.info &&
                      pass.first_routine != record.value;
  if (repeat) {
    return;
  }
  pass = {.tid = record.tid,
          .irp = record.irp,
          .object = record.object,
          .first_routine = record.value,
          .major = record.info};
  StoredEvent row = RowOf(held, FilterKind(record.info));
  row.value = 0;  // The callback's address.
  row.info = 0;
  StoreNamed(held, row, names_.File(record.object, record.key, !held.late));
}

}  // namespace qi::capture::detail
