#include "container_processes.h"

#include <cstddef>
#include <cstdint>

#include "event_names.h"
#include "qi/capture/raw_record.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr std::uint32_t kReparseGlobal = 0x368;
constexpr int kMostAncestors = 256;  // Past it the chain is damaged.

[[nodiscard]] bool Marks(const HeldRecord& held) {
  const RawRecord& record = held.record;
  return (record.operation == Operation::kRegOpenKey ||
          record.operation == Operation::kRegCreateKey) &&
         (record.flags & record_flag::kHasStatus) != 0 && record.status == kReparseGlobal &&
         !IsWholeKey(Utf16Text(held.Bytes(Part::kName)));
}

}  // namespace

void ContainerProcesses::Arrived(const HeldRecord& held) {
  if (Marks(held)) {
    ++waiting_[held.record.pid];
    any_ = true;
  }
}

void ContainerProcesses::Taken(const HeldRecord& held, ProcessInstance& process) {
  if (!Marks(held)) {
    return;
  }
  process.in_container = true;
  const auto waiting = waiting_.find(held.record.pid);
  if (waiting != waiting_.end() && --waiting->second == 0) {
    waiting_.erase(waiting);
  }
}

bool ContainerProcesses::Has(const ProcessTracker& processes, std::uint32_t id) const {
  if (!any_ || id == 0) {
    return false;
  }
  for (int i = 0; i < kMostAncestors; ++i) {
    const ProcessInstance* process = processes.Instance(id);
    if (process == nullptr || process->in_container || waiting_.contains(process->info.key.pid)) {
      return true;
    }
    if (process->parent == 0) {
      return false;
    }
    id = process->parent;
  }
  return true;
}

std::size_t ContainerProcesses::RetainedBytes() const noexcept {
  constexpr std::size_t kNode = (2 * sizeof(std::uint32_t)) + (2 * sizeof(void*));
  return waiting_.size() * kNode;
}

}  // namespace qi::capture::detail
