// The Merger's file, view map and filter operations.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "file_renames.h"
#include "merger.h"
#include "qi/capture/decoders.h"
#include "qi/native/text.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kFirstFailure = 0x80000000;  // Warnings and errors.
constexpr int kMostLookedAt = 256;  // Records of a file key that NameShownAfter looks at.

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
    if (after.gap != held.gap) {
      return;  // This one's completion may be lost, and the next one another use's.
    }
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
    held_.SetJoined(held, Utf16Text(after.Bytes(Part::kDetail)));
    held.joined_from = record.operation;
  }
}

void Merger::OnPath(HeldRecord& held, std::uint32_t slot) {
  for (std::uint32_t at = held_.At(slot).next; at != kNoSlot; at = held_.At(at).next) {
    HeldRecord& after = held_.At(at);
    if (after.gap != held.gap) {
      break;
    }
    if (after.used) {
      continue;
    }
    if (SetsInformation(after.record.operation) && after.record.object == held.record.object &&
        !after.joined) {
      held_.SetJoined(after, Utf16Text(held.Bytes(Part::kDetail)));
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
  const bool lost = (row.flags & event_flag::kUnpaired) != 0;
  const auto rename = [&](std::wstring to) {
    return FileRename{
        .key = record.key,
        .object = record.object,
        .from = found.name,
        .to = to.empty() ? nullptr : std::make_shared<const std::wstring>(std::move(to)),
        .time = record.time,
        .end = record.time + std::max(row.duration, std::int64_t{0})};
  };
  if (record.operation == Operation::kFileClose) {
    names_.EraseFile(record.object, record.time);
  } else if (held.joined_from == Operation::kFileRenamePath && succeeded && !held.late) {
    names_.RenameFile(rename(std::move(detail)));
  } else if (held.joined_from == Operation::kFileRenamePath && !held.late && lost) {
    names_.ExpectRename(rename(std::move(detail)));
  } else if (record.operation == Operation::kFileRename && !held.joined && succeeded) {
    names_.RenameFile(rename({}));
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
  EventNames::Found found = names_.File(0, held.record.key, false);
  if (!found.name) {
    found = NameShownAfter(held);
  }
  StoreNamed(held, row, found);
}

EventNames::Found Merger::NameShownAfter(const HeldRecord& held) {
  // A marker does not tell when in its channel the records before it were lost.
  if (held.late || held_.HoldsGap()) {
    return {};
  }
  std::optional<std::wstring> given;  // By the key's name records after the map.
  std::uint32_t at = held.next;
  for (int looked = 0; at != kNoSlot && looked < kMostLookedAt; ++looked) {
    const HeldRecord& after = held_.At(at);
    at = after.next;
    if (after.record.operation == Operation::kKernelFileNameDelete) {
      return {};
    }
    if (after.record.operation == Operation::kKernelFileName) {
      std::wstring name = Utf16Text(after.Bytes(Part::kName));
      if (given && !native::EqualsIgnoringCase(*given, name)) {
        return {};
      }
      given = std::move(name);
      continue;
    }
    if (after.record.operation != Operation::kKernelFileOperation) {
      continue;
    }
    // Names are as of the map: no record after it has been taken.
    EventNames::Found found = names_.File(after.record.object, held.record.key, false);
    // A name of the start can be of an object closed and used again before the sessions started.
    if (!found.name || found.time == kBeforeCapture || found.time < gap_) {
      continue;
    }
    const std::uint32_t change = held_.FirstChange(after.record.object);
    if (change != kNoSlot && held_.At(change).Order() < after.Order()) {
      continue;
    }
    return !given || native::EqualsIgnoringCase(*given, *found.name) ? found : EventNames::Found{};
  }
  return {};
}

void Merger::OnFilter(const HeldRecord& held) {
  const RawRecord& record = held.record;
  if (filter_passes_.Repeats(record)) {
    return;
  }
  StoredEvent row = RowOf(held, FilterKind(record.info));
  row.value = 0;  // The callback's address.
  row.info = 0;
  StoreNamed(held, row, names_.File(record.object, record.key, !held.late));
}

}  // namespace qi::capture::detail
