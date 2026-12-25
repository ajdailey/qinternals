// The Merger's registry, process and network operations.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "merger.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

// The lengths a command line that Windows cut has: 512 or 1024 characters, the last a terminator or
// not.
constexpr std::array<std::size_t, 4> kCutLengths{511, 512, 1023, 1024};

constexpr std::uint32_t kFirstFailure = 0x80000000;

// The kind of `operation`, `first` for the first of a run both enumerations list in one order.
[[nodiscard]] EventKind InRun(Operation operation, Operation first, EventKind kind) noexcept {
  return static_cast<EventKind>(static_cast<unsigned>(kind) + static_cast<unsigned>(operation) -
                                static_cast<unsigned>(first));
}
static_assert(static_cast<unsigned>(Operation::kRegSetSecurity) -
                  static_cast<unsigned>(Operation::kRegCreateKey) ==
              static_cast<unsigned>(EventKind::kRegSetSecurity) -
                  static_cast<unsigned>(EventKind::kRegCreateKey));
static_assert(static_cast<unsigned>(Operation::kUdpReceive) -
                  static_cast<unsigned>(Operation::kTcpSend) ==
              static_cast<unsigned>(EventKind::kUdpReceive) -
                  static_cast<unsigned>(EventKind::kTcpSend));

}  // namespace

void Merger::OnRegistry(const HeldRecord& held) {
  const RawRecord& record = held.record;
  StoredEvent row =
      RowOf(held, InRun(record.operation, Operation::kRegCreateKey, EventKind::kRegCreateKey));
  const bool failed = (row.flags & event_flag::kHasStatus) != 0 && row.status >= kFirstFailure;
  const std::wstring name = Utf16Text(held.Bytes(Part::kName));
  const std::wstring second = Utf16Text(held.Bytes(Part::kDetail));
  // A name the table gave can be older than a gap. One without a base is the end of the key's name,
  // and so is every name joined to it.
  const auto name_flags = [this](const EventNames::Found& found, const std::wstring& path) {
    return static_cast<std::uint8_t>(
        (found.name && found.time < gap_ ? event_flag::kNameBeforeGap : 0U) |
        (!path.empty() && !IsWholeKey(path) ? event_flag::kPartialPath : 0U));
  };
  // A late record's address can have had another key before the name was learned. In a container
  // the name an open asked for is not the key's.
  const auto key_name = [this, &held](std::uint64_t object) {
    EventNames::Found found = names_.Key(object);
    const bool uncertain =
        (held.late && found.time > held.record.time) || containers_.Has(processes_, found.opener);
    return uncertain ? EventNames::Found{} : found;
  };
  if (record.operation == Operation::kRegCreateKey || record.operation == Operation::kRegOpenKey) {
    const EventNames::Found base = second.empty() ? key_name(record.key) : EventNames::Found{};
    std::wstring path = JoinKey(base.name ? std::wstring_view(*base.name) : second, name);
    row.flags |= name_flags(base, path);
    ProcessInstance& process = processes_.At(record.pid, row.time);
    containers_.Taken(held, process);
    Store(held, row, process, path);
    if (failed || held.late) {
      names_.EraseKey(record.object, record.time);
    } else {
      names_.SetKey(record.object, std::move(path), record.time, process.info.id);
    }
    return;
  }
  const EventNames::Found found = key_name(record.object);
  // The event's own key name is set in rundown records only.
  const std::wstring path = JoinKey(found.name ? std::wstring_view(*found.name) : name, second);
  row.flags |= name_flags(found, path);
  Store(held, row, processes_.At(record.pid, row.time), path);
  if (record.operation == Operation::kRegCloseKey) {
    names_.EraseKey(record.object, record.time);
  }
}

void Merger::OnProcessStart(HeldRecord& held, std::uint32_t slot) {
  const RawRecord& record = held.record;
  // One no source has introduced gets its instance, which Started looks up.
  static_cast<void>(processes_.At(record.info2, record.time));
  ProcessInstance& child =
      processes_.Started({.pid = record.pid, .create_time = record.value}, record.info2,
                         Utf16Text(held.Bytes(Part::kName)), record.time);
  // The kernel session's record of this start can be the later one.
  for (std::uint32_t at = held_.At(slot).next; at != kNoSlot && !child.from_kernel;
       at = held_.At(at).next) {
    HeldRecord& after = held_.At(at);
    if (after.used) {
      continue;
    }
    if (after.record.operation == Operation::kKernelProcessStart) {
      after.used = true;
      child.from_kernel = true;
      processes_.SetCommandLine(child, CommandLineOf(after, record.value));
    }
    break;
  }
  const ProcessInfo info = child.info;
  StoredEvent create = RowOf(held, EventKind::kProcessCreate);
  create.value = info.key.pid;
  const std::uint8_t cut = info.command_line_cut ? event_flag::kCutDetail : std::uint8_t{0};
  create.flags |= cut;
  Store(held, create, processes_.At(info.parent_pid, record.time), info.image, info.command_line);
  StoredEvent start = RowOf(held, EventKind::kProcessStart);
  start.value = 0;
  start.flags |= cut;
  Store(held, start, processes_.At(info.key.pid, record.time), info.image, info.command_line);
}

CommandLine Merger::CommandLineOf(const HeldRecord& held, std::uint64_t create_time) const {
  std::wstring own = Utf16Text(held.Bytes(Part::kDetail));
  own.erase(own.find_last_not_of(L'\0') + 1);  // A cut text can keep its terminator.
  // The PID can be another process's by the time of the read.
  const bool same = held.joined && create_time != 0 && held.joined_create_time == create_time &&
                    held.joined->starts_with(own);
  if (same) {
    return {.text = *held.joined};
  }
  const bool cut = std::ranges::contains(kCutLengths, own.size());
  return {.text = std::move(own), .cut = cut};
}

void Merger::OnKernelProcessStart(const HeldRecord& held) {
  const RawRecord& record = held.record;
  KernelProcess named{
      .pid = record.pid, .parent_pid = record.info2, .name = AnsiText(held.Bytes(Part::kName))};
  ProcessInstance& process = record.operation == Operation::kKernelProcessStart
                                 ? processes_.KernelStarted(std::move(named), record.time)
                                 : processes_.Running(std::move(named), record.time);
  std::uint64_t create_time = process.info.key.create_time;
  if (create_time == 0 && held.next != kNoSlot) {
    // The other session's record of this start can be the later one.
    const RawRecord& after = held_.At(held.next).record;
    create_time = after.operation == Operation::kProcessStart ? after.value : 0;
  }
  processes_.SetCommandLine(process, CommandLineOf(held, create_time));
}

void Merger::OnProcess(const HeldRecord& held) {
  const RawRecord& record = held.record;
  switch (record.operation) {
    case Operation::kProcessStop: {
      const ProcessInstance& process = processes_.At(record.pid, record.time);
      Store(held, RowOf(held, EventKind::kProcessExit), process, process.info.image);
      processes_.Exited(record.pid, record.time);
      return;
    }
    case Operation::kKernelProcessEnd:
      processes_.Exited(record.pid, record.time);
      return;
    case Operation::kThreadStart:
    case Operation::kThreadStop:
      Store(held,
            RowOf(held, record.operation == Operation::kThreadStart ? EventKind::kThreadCreate
                                                                    : EventKind::kThreadExit),
            processes_.At(record.pid, record.time), {});
      return;
    case Operation::kImageLoad:
    case Operation::kImageUnload: {
      ProcessInstance& process = processes_.At(record.pid, record.time);
      const bool load = record.operation == Operation::kImageLoad;
      std::wstring path;
      if (load) {
        path = Utf16Text(held.Bytes(Part::kName));
        processes_.Loaded(process, record.key, record.value, path);
      } else {
        path = processes_.UnloadPath(process, record.key);
      }
      StoredEvent row = RowOf(held, load ? EventKind::kImageLoad : EventKind::kImageUnload);
      row.value2 = record.key;
      Store(held, row, process, path);
      if (!load) {
        processes_.Unloaded(process, record.key);
      }
      return;
    }
    default:
      return;
  }
}

void Merger::OnNetwork(const HeldRecord& held) {
  const RawRecord& record = held.record;
  const std::wstring path = AddressPair(record, held.Bytes(Part::kName), held.Bytes(Part::kDetail));
  Store(held, RowOf(held, InRun(record.operation, Operation::kTcpSend, EventKind::kTcpSend)),
        processes_.At(record.pid, record.time), path);
}

}  // namespace qi::capture::detail
