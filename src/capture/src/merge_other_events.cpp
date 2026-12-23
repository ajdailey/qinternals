// The Merger's registry, process and network operations.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "merger.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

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
  const auto before_gap = [this](const EventNames::Found& found) {
    return found.name && found.time < gap_ ? event_flag::kNameBeforeGap : std::uint8_t{0};
  };
  if (record.operation == Operation::kRegCreateKey || record.operation == Operation::kRegOpenKey) {
    const EventNames::Found base = names_.Key(record.key);
    std::wstring path =
        JoinKey(base.name && second.empty() ? std::wstring_view(*base.name) : second, name);
    row.flags |= second.empty() ? before_gap(base) : std::uint8_t{0};
    Store(held, row, processes_.At(record.pid, row.time), path);
    if (failed || held.late) {
      names_.EraseKey(record.object, record.time);
    } else {
      names_.SetKey(record.object, std::move(path), record.time);
    }
    return;
  }
  const EventNames::Found found = names_.Key(record.object);
  row.flags |= before_gap(found);
  // The event's own key name is set in rundown records only.
  const std::wstring path = JoinKey(found.name ? std::wstring_view(*found.name) : name, second);
  Store(held, row, processes_.At(record.pid, row.time), path);
  if (record.operation == Operation::kRegCloseKey) {
    names_.EraseKey(record.object, record.time);
  }
}

void Merger::OnProcessStart(HeldRecord& held, std::uint32_t slot) {
  const RawRecord& record = held.record;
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
      processes_.SetCommandLine(
          child, after.joined ? *after.joined : Utf16Text(after.Bytes(Part::kDetail)));
    }
    break;
  }
  const ProcessInfo info = child.info;
  StoredEvent create = RowOf(held, EventKind::kProcessCreate);
  create.value = info.key.pid;
  Store(held, create, processes_.At(info.parent_pid, record.time), info.image, info.command_line);
  StoredEvent start = RowOf(held, EventKind::kProcessStart);
  start.value = 0;
  Store(held, start, processes_.At(info.key.pid, record.time), info.image, info.command_line);
}

void Merger::OnKernelProcessStart(const HeldRecord& held) {
  const RawRecord& record = held.record;
  KernelProcess named{
      .pid = record.pid, .parent_pid = record.info2, .name = AnsiText(held.Bytes(Part::kName))};
  ProcessInstance& process = record.operation == Operation::kKernelProcessStart
                                 ? processes_.KernelStarted(std::move(named), record.time)
                                 : processes_.Running(std::move(named), record.time);
  processes_.SetCommandLine(process,
                            held.joined ? *held.joined : Utf16Text(held.Bytes(Part::kDetail)));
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
      } else if (const ModuleInfo* module = processes_.ModuleAt(process, record.key)) {
        path = module->path;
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
