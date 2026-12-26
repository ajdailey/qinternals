#include "qi/capture/event_segment.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>

namespace qi::capture {

StoredEvent SegmentWriter::Row(const EventDraft& draft) {
  StoredEvent row = draft.fields;
  row.path = strings_.Intern(draft.path);
  row.detail = strings_.Intern(draft.detail);
  if (draft.process != nullptr) {
    row.process = Process(*draft.process);
  }
  return row;
}

std::span<const std::uint32_t> SegmentWriter::Stack(const DraftStack& stack) {
  const ModuleVersions versions =
      stack.modules != nullptr ? stack.modules->Versions() : ModuleVersions{};
  stack_.clear();
  for (std::span<const std::uint64_t> rest = stack.addresses; !rest.empty();) {
    const bool kernel = IsKernelAddress(rest.front());
    const auto end = std::ranges::find_if(
        rest, [kernel](std::uint64_t address) { return IsKernelAddress(address) != kernel; });
    const auto part = rest.first(static_cast<std::size_t>(std::distance(rest.begin(), end)));
    AddPart({.modules = kernel ? versions.kernel : versions.user, .addresses = part},
            stack.modules);
    rest = rest.subspan(part.size());
  }
  return stack_;
}

void SegmentWriter::AddPart(const StackIndex::Key& part, const ModuleSource* modules) {
  if (stacks_.Find(part, stack_)) {
    return;
  }
  const std::size_t before = stack_.size();
  for (const std::uint64_t address : part.addresses) {
    stack_.push_back(Frame(address, modules != nullptr ? modules->ModuleAt(address) : nullptr));
  }
  stacks_.Add(part, std::span(stack_).subspan(before));
}

std::uint32_t SegmentWriter::Frame(std::uint64_t address, const ModuleInfo* module) {
  const FrameKey key{.address = address, .module = module != nullptr ? Module(*module) : kNoModule};
  if (const std::optional<std::uint32_t> known = frames_.Find(key)) {
    return *known;
  }
  const std::uint32_t added =
      segment_->frames.Add({.address = key.address, .module = key.module}).value_or(0);
  frames_.Set(key, added);
  return added;
}

std::uint32_t SegmentWriter::Process(const ProcessInfo& process) {
  constexpr unsigned kRevisionBits = 32;
  const std::uint64_t key = (std::uint64_t{process.id} << kRevisionBits) | process.revision;
  if (const std::optional<std::uint32_t> known = processes_.Find(key)) {
    return *known;
  }
  const std::uint32_t added = segment_->processes
                                  .Add({.create_time = process.key.create_time,
                                        .pid = process.key.pid,
                                        .parent_pid = process.parent_pid,
                                        .image = strings_.Intern(process.image),
                                        .command_line = strings_.Intern(process.command_line)})
                                  .value_or(0);
  processes_.Set(key, added);
  return added;
}

std::uint32_t SegmentWriter::Module(const ModuleInfo& module) {
  if (const std::optional<std::uint32_t> known = modules_.Find(module.id)) {
    return *known;
  }
  const std::uint32_t added =
      segment_->modules
          .Add({.base = module.base, .size = module.size, .path = strings_.Intern(module.path)})
          .value_or(kNoModule);
  modules_.Set(module.id, added);
  return added;
}

bool SegmentWriter::HasRoom(std::size_t frames) const noexcept {
  return segment_->processes.size() < decltype(segment_->processes)::kMaxRows &&
         segment_->modules.size() + frames <= decltype(segment_->modules)::kMaxRows &&
         segment_->frames.size() + frames <= decltype(segment_->frames)::kMaxRows;
}

StoreBytes SegmentWriter::RetainedBytes() const noexcept {
  return {.chunks = 0,
          .strings = segment_->strings.RetainedBytes(),
          .processes = segment_->processes.RetainedBytes(),
          .modules = segment_->modules.RetainedBytes(),
          .frames = segment_->frames.RetainedBytes(),
          .indexes = strings_.RetainedBytes() + processes_.RetainedBytes() +
                     modules_.RetainedBytes() + frames_.RetainedBytes() + stacks_.RetainedBytes()};
}

}  // namespace qi::capture
