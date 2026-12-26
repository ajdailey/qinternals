#include "process_tracker.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace qi::capture::detail {
namespace {

constexpr wchar_t kLastAscii = 0x7F;

[[nodiscard]] constexpr wchar_t Lower(wchar_t c) noexcept {
  return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

[[nodiscard]] std::wstring_view FileNameOf(std::wstring_view path) {
  const std::size_t slash = path.find_last_of(L'\\');
  return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

// Whether the image file `file` can be the process a Process event calls `name`, which can be cut.
[[nodiscard]] bool SameImage(std::wstring_view file, std::wstring_view name) {
  return !name.empty() && file.size() >= name.size() &&
         std::ranges::equal(file.substr(0, name.size()), name, {}, Lower, Lower);
}

// Whether a Process event's name can tell that a PID is another process's now. A process without an
// image file (Idle, a compressed-memory store) has two names, and a name with a byte above ASCII is
// in a code page the record does not give.
[[nodiscard]] bool TellsReuse(std::wstring_view name) {
  return name.contains(L'.') &&
         std::ranges::none_of(name, [](wchar_t c) { return c > kLastAscii; });
}

[[nodiscard]] std::size_t TextBytes(const ProcessInfo& info) noexcept {
  return (info.image.size() + info.command_line.size()) * sizeof(wchar_t);
}

}  // namespace

ProcessTracker::ProcessTracker(const TrackerLimits& limits, std::int64_t join_window,
                               std::span<const KnownProcess> running)
    : limits_(limits), join_window_(join_window) {
  for (const KnownProcess& process : running) {
    ProcessInstance& instance = Create(process.key.pid, kBeforeCapture);
    instance.info.key = process.key;
    instance.info.parent_pid = process.parent_pid;
    SetImage(instance, process.name);
  }
  for (auto& [id, instance] : instances_) {
    FindParent(instance);
  }
}

bool ProcessTracker::MarkInContainer(std::uint32_t id) {
  ProcessInstance* process = Find(id);
  return process != nullptr && !std::exchange(process->in_container, true);
}

const ProcessInstance* ProcessTracker::Instance(std::uint32_t id) const {
  const auto found = instances_.find(id);
  return found != instances_.end() ? &found->second : nullptr;
}

void ProcessTracker::FindParent(ProcessInstance& process) {
  if (process.parent != 0) {
    return;
  }
  const ProcessInstance* parent = RanAt(Newest(process.info.parent_pid), process.start);
  // One created later has the PID of a parent that ended.
  const std::uint64_t created = process.info.key.create_time;
  if (parent != nullptr && parent != &process &&
      (created == 0 || parent->info.key.create_time <= created)) {
    process.parent = parent->info.id;
  }
}

ProcessInstance* ProcessTracker::Find(std::uint32_t id) {
  const auto found = instances_.find(id);
  return found != instances_.end() ? &found->second : nullptr;
}

ProcessInstance* ProcessTracker::Newest(std::uint32_t pid) {
  const auto found = newest_.find(pid);
  return found != newest_.end() ? Find(found->second) : nullptr;
}

ProcessInstance* ProcessTracker::RanAt(ProcessInstance* newest, std::int64_t time) {
  ProcessInstance* process = newest;
  while (process != nullptr && process->start > time) {
    process = Find(process->older);
  }
  return process;
}

ProcessInstance& ProcessTracker::At(std::uint32_t pid, std::int64_t time) {
  ProcessInstance* process = RanAt(Newest(pid), time);
  // Events of a process can follow its exit, but not past a gap that may hide the PID's reuse.
  const bool stale = process != nullptr && process->end < gap_ && gap_ <= time;
  if (process == nullptr || stale) {
    const auto evicted = evicted_running_.find(pid);
    const std::uint32_t before = evicted != evicted_running_.end() ? evicted->second : 0;
    process = &Create(pid, time);
    process->unknown = true;
    process->parent = before;
  }
  return *process;
}

ProcessInstance& ProcessTracker::Create(std::uint32_t pid, std::int64_t start) {
  evicted_running_.erase(pid);
  const std::uint32_t id = next_id_++;
  ProcessInstance& created =
      instances_
          .insert_or_assign(
              id, ProcessInstance{.info = {.id = id, .key = {.pid = pid}}, .start = start})
          .first->second;
  ProcessInstance* newer = nullptr;
  ProcessInstance* older = Newest(pid);
  while (older != nullptr && older->start > start) {
    newer = older;
    older = Find(older->older);
  }
  if (older != nullptr) {
    created.older = older->info.id;
    End(*older, start);
  }
  if (newer != nullptr) {
    newer->older = id;
    End(created, newer->start);
  } else {
    newest_[pid] = id;
  }
  Trim(id);
  return created;
}

ProcessInstance& ProcessTracker::StartedAt(const ProcessKey& key, std::int64_t time, Channel from) {
  const bool from_manifest = from == Channel::kManifest;
  ProcessInstance* newest = Newest(key.pid);
  bool same = false;
  if (newest != nullptr) {
    const std::uint64_t known = newest->info.key.create_time;
    const bool near = newest->start != kBeforeCapture && newest->end == kNotEnded &&
                      std::max(time, newest->start) - std::min(time, newest->start) <= join_window_;
    const bool had_this = from_manifest ? newest->from_manifest : newest->from_kernel;
    same = key.create_time != 0 && known != 0 ? known == key.create_time : near && !had_this;
  }
  ProcessInstance& process = same ? *newest : Create(key.pid, time);
  (from_manifest ? process.from_manifest : process.from_kernel) = true;
  process.unknown = false;
  ++process.info.revision;
  return process;
}

ProcessInstance& ProcessTracker::Started(const ProcessKey& key, std::uint32_t parent_pid,
                                         std::wstring image, std::int64_t time) {
  ProcessInstance& process = StartedAt(key, time, Channel::kManifest);
  process.info.key.create_time = key.create_time;
  process.info.parent_pid = parent_pid;
  FindParent(process);
  SetImage(process, std::move(image));
  return process;
}

ProcessInstance& ProcessTracker::KernelStarted(KernelProcess record, std::int64_t time) {
  ProcessInstance& process = StartedAt({.pid = record.pid}, time, Channel::kKernel);
  if (!process.from_manifest) {
    process.info.parent_pid = record.parent_pid;
    FindParent(process);
    SetImage(process, std::move(record.name));
  }
  return process;
}

ProcessInstance& ProcessTracker::Running(KernelProcess record, std::int64_t time) {
  ProcessInstance* newest = Newest(record.pid);
  const bool known = newest != nullptr && newest->end == kNotEnded && !newest->unknown;
  if (known &&
      (!TellsReuse(record.name) || SameImage(FileNameOf(newest->info.image), record.name))) {
    return *newest;
  }
  // The PID of a listed process that exited before the sessions started.
  const std::uint32_t exited = known && newest->start == kBeforeCapture ? newest->info.id : 0;
  ProcessInstance& process = newest != nullptr && newest->unknown && newest->end == kNotEnded
                                 ? *newest
                                 : Create(record.pid, time);
  process.unknown = false;
  process.info.parent_pid = record.parent_pid;
  FindParent(process);
  SetImage(process, std::move(record.name));
  ++process.info.revision;
  if (ProcessInstance* old = exited != 0 ? Find(exited) : nullptr) {
    process.modules = std::exchange(old->modules, ModuleList());
  }
  // Its images can have been listed first.
  for (const std::unique_ptr<const ModuleInfo>& module : process.modules.modules()) {
    CompleteImage(process, module->path);
  }
  return process;
}

void ProcessTracker::SetImage(ProcessInstance& process, std::wstring image) {
  text_bytes_ -= TextBytes(process.info);
  process.info.image = std::move(image);
  text_bytes_ += TextBytes(process.info);
  Trim(process.info.id);
}

void ProcessTracker::SetCommandLine(ProcessInstance& process, CommandLine command_line) {
  if (!command_line.text.empty() && (process.info.command_line != command_line.text ||
                                     process.info.command_line_cut != command_line.cut)) {
    text_bytes_ -= TextBytes(process.info);
    process.info.command_line = std::move(command_line.text);
    process.info.command_line_cut = command_line.cut;
    text_bytes_ += TextBytes(process.info);
    ++process.info.revision;
    Trim(process.info.id);
  }
}

void ProcessTracker::Exited(std::uint32_t pid, std::int64_t time) {
  if (ProcessInstance* process = RanAt(Newest(pid), time)) {
    End(*process, time);
  } else {
    evicted_running_.erase(pid);
  }
}

void ProcessTracker::End(ProcessInstance& process, std::int64_t time) {
  if (process.end == kNotEnded) {
    process.end = time;
    ended_.push_back(process.info.id);
  }
}

void ProcessTracker::Loaded(ProcessInstance& process, std::uint64_t base, std::uint64_t size,
                            std::wstring path) {
  const auto full = [this] {
    return modules_ >= limits_.modules || module_text_bytes_ >= limits_.module_text_bytes;
  };
  while (full() && !ended_.empty() && ended_.front() != process.info.id) {
    Remove(ended_.front());
  }
  if (full()) {
    ++modules_refused_;
    return;
  }
  ModuleList& list = IsKernelAddress(base) ? kernel_modules_ : process.modules;
  module_text_bytes_ -= list.text_bytes();
  modules_ += static_cast<std::size_t>(list.Load(next_module_++, base, size, std::move(path)));
  module_text_bytes_ += list.text_bytes();
}

void ProcessTracker::Listed(ProcessInstance& process, ListedImage image) {
  if ((IsKernelAddress(image.base) ? kernel_modules_ : process.modules)
          .Overlaps(image.base, image.size)) {
    return;
  }
  CompleteImage(process, image.path);
  Loaded(process, image.base, image.size, std::move(image.path));
}

bool ProcessTracker::ListedAtStart(std::uint32_t pid, ListedImage image) {
  ProcessInstance* process = Newest(pid);
  if (process == nullptr || process->start != kBeforeCapture || process->end != kNotEnded) {
    return false;
  }
  Listed(*process, std::move(image));
  return true;
}

void ProcessTracker::KernelLoaded(ProcessInstance& process, ListedImage image) {
  if ((IsKernelAddress(image.base) ? kernel_modules_ : process.modules)
          .Has(image.base, image.size)) {
    return;
  }
  CompleteImage(process, image.path);
  Loaded(process, image.base, image.size, std::move(image.path));
}

void ProcessTracker::CompleteImage(ProcessInstance& process, std::wstring_view path) {
  if (!process.info.image.contains(L'\\') && path.contains(L'\\') &&
      SameImage(FileNameOf(path), process.info.image)) {
    SetImage(process, std::wstring(path));
    ++process.info.revision;
  }
}

void ProcessTracker::Unloaded(ProcessInstance& process, std::uint64_t base) {
  ModuleList& list = IsKernelAddress(base) ? kernel_modules_ : process.modules;
  module_text_bytes_ -= list.text_bytes();
  modules_ -= list.Unload({.id = next_module_++, .base = base}) ? 1U : 0U;
  module_text_bytes_ += list.text_bytes();
}

std::uint32_t ProcessTracker::OwnerOf(const ProcessInstance& process, std::uint64_t base) noexcept {
  return IsKernelAddress(base) ? 0 : process.info.id;
}

void ProcessTracker::KernelUnloaded(ProcessInstance& process, std::uint64_t base) {
  const ModuleInfo* module = ModuleAt(process, base);
  if (module == nullptr || module->base != base) {
    return;
  }
  unloads_.push_back({.process = OwnerOf(process, base), .base = base, .path = module->path});
  if (unloads_.size() > kUnloads) {
    unloads_.pop_front();
  }
  Unloaded(process, base);
}

std::wstring ProcessTracker::UnloadPath(const ProcessInstance& process, std::uint64_t base) const {
  if (const ModuleInfo* module = ModuleAt(process, base)) {
    return module->path;
  }
  for (const Unload& unload : unloads_ | std::views::reverse) {
    if (unload.base == base && unload.process == OwnerOf(process, base)) {
      return unload.path;
    }
  }
  return {};
}

const ModuleInfo* ProcessTracker::ModuleAt(const ProcessInstance& process,
                                           std::uint64_t address) const {
  return (IsKernelAddress(address) ? kernel_modules_ : process.modules).Find(address);
}

std::size_t ProcessTracker::RetainedBytes() const noexcept {
  constexpr std::size_t kInstance = sizeof(ProcessInstance) + kNodeBytes;
  constexpr std::size_t kNewest = (2 * sizeof(std::uint32_t)) + kNodeBytes;
  constexpr std::size_t kModule = sizeof(ModuleInfo) + sizeof(void*);
  std::size_t unloads = unloads_.size() * sizeof(Unload);
  for (const Unload& unload : unloads_) {
    unloads += unload.path.size() * sizeof(wchar_t);
  }
  return unloads + (instances_.size() * kInstance) +
         ((newest_.size() + evicted_running_.size()) * kNewest) +
         (ended_.size() * sizeof(std::uint32_t)) + (modules_ * kModule) + text_bytes_ +
         module_text_bytes_;
}

void ProcessTracker::Trim(std::uint32_t keep) {
  while (instances_.size() > limits_.instances || text_bytes_ > limits_.text_bytes) {
    std::uint32_t victim = instances_.begin()->first;
    for (const std::uint32_t id : ended_ | std::views::take(2)) {
      if (id != keep) {
        victim = id;
        break;
      }
    }
    if (victim == keep) {
      return;
    }
    Remove(victim);
  }
}

void ProcessTracker::Remove(std::uint32_t id) {
  const auto found = instances_.find(id);
  if (found != instances_.end()) {
    const ProcessInstance& process = found->second;
    modules_ -= process.modules.size();
    module_text_bytes_ -= process.modules.text_bytes();
    text_bytes_ -= TextBytes(process.info);
    const auto newest = newest_.find(process.info.key.pid);
    if (newest != newest_.end() && newest->second == id) {
      newest_.erase(newest);
      if (process.end == kNotEnded) {
        evicted_running_[process.info.key.pid] = id;
      }
    }
    ++evicted_;
    instances_.erase(found);
  }
  std::erase(ended_, id);
}

}  // namespace qi::capture::detail
