#include "container_processes.h"

#include <cstddef>
#include <cstdint>

#include "event_names.h"
#include "qi/capture/raw_record.h"
#include "record_text.h"

namespace qi::capture::detail {
namespace {

constexpr int kMostAncestors = 256;  // Past it the chain is damaged.

}  // namespace

void ContainerProcesses::Expect(std::uint32_t pid) {
  ++waiting_[pid];
  any_ = true;
}

void ContainerProcesses::Passed(std::uint32_t pid) {
  const auto waiting = waiting_.find(pid);
  if (waiting != waiting_.end() && --waiting->second == 0) {
    waiting_.erase(waiting);
  }
}

void ContainerProcesses::Mark(ProcessTracker& processes, std::uint32_t id) {
  any_ = true;
  marked_ += processes.MarkInContainer(id) ? 1U : 0U;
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
