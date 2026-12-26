#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "module_list.h"
#include "name_table.h"
#include "qi/capture/event.h"
#include "qi/capture/known_process.h"

namespace qi::capture::detail {

inline constexpr std::int64_t kNotEnded = std::numeric_limits<std::int64_t>::max();

// One process from its start to its exit.
struct ProcessInstance {
  ProcessInfo info;
  std::int64_t start = kBeforeCapture;
  std::int64_t end = kNotEnded;
  std::uint32_t older = 0;     // The PID's instance before this one; 0 for none.
  std::uint32_t parent = 0;    // The id of the instance that started it, or that was evicted while
                               // the process ran; 0 when not known.
  bool from_manifest = false;  // Which start records it has had.
  bool from_kernel = false;
  bool unknown = false;       // Made for a PID no source has introduced.
  bool in_container = false;  // Set by MarkInContainer.
  ModuleList modules{};
};

struct TrackerLimits {
  static constexpr std::size_t kInstances = 65536;
  static constexpr std::size_t kModules = 262144;
  static constexpr std::size_t kTextBytes = std::size_t{64} << 20;

  std::size_t instances = kInstances;
  std::size_t modules = kModules;
  std::size_t text_bytes = kTextBytes;         // Of the instances' images and command lines,
  std::size_t module_text_bytes = kTextBytes;  // and of the modules' paths.
};

// What the kernel session's record of a process says; the name is the ANSI file name.
struct KernelProcess {
  std::uint32_t pid = 0;
  std::uint32_t parent_pid = 0;
  std::wstring name{};
};

struct CommandLine {
  std::wstring text{};
  bool cut = false;  // ProcessInfo::command_line_cut.
};

struct ListedImage {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  std::wstring path{};
};

// Every process instance of the capture by PID and time, so a record of a reused PID is attributed
// to the instance that ran at its time. An instance starts with the start list, a start record of
// either session, the kernel session's rundown, or the first record of an unknown PID. Bounded:
// past a limit the instance that ended first goes, then the oldest, each counted; a module past its
// limits is refused once no ended instance is left to go.
class ProcessTracker {
 public:
  // `join_window`: how far apart one start's records of the two sessions may be.
  ProcessTracker(const TrackerLimits& limits, std::int64_t join_window,
                 std::span<const KnownProcess> running);

  // The instance of `pid` at `time`, made when there is none.
  [[nodiscard]] ProcessInstance& At(std::uint32_t pid, std::int64_t time);
  // The instance with ProcessInfo::id `id`; null once it was evicted.
  [[nodiscard]] const ProcessInstance* Instance(std::uint32_t id) const;
  // Sets the instance's in_container, if it is still there; whether it was not set before.
  bool MarkInContainer(std::uint32_t id);
  // Kernel-Process's start; `image` is the NT path.
  ProcessInstance& Started(const ProcessKey& key, std::uint32_t parent_pid, std::wstring image,
                           std::int64_t time);
  // The kernel session's start.
  ProcessInstance& KernelStarted(KernelProcess record, std::int64_t time);
  // The kernel session's record of a process that was running when the session started. One beside
  // a process of the start's list, which has exited, takes the images ListedAtStart gave that one.
  ProcessInstance& Running(KernelProcess record, std::int64_t time);
  // An empty one says nothing.
  void SetCommandLine(ProcessInstance& process, CommandLine command_line);
  void Exited(std::uint32_t pid, std::int64_t time);

  void Loaded(ProcessInstance& process, std::uint64_t base, std::uint64_t size, std::wstring path);
  // An image of the start's rundown, which `process` had loaded by then. One that overlaps an image
  // known already is older news. The process's own image gives its path to a process known by file
  // name only.
  void Listed(ProcessInstance& process, ListedImage image);
  // Listed for a PID whose newest instance is one of the start's list that has not ended, whatever
  // the time; whether it is one.
  [[nodiscard]] bool ListedAtStart(std::uint32_t pid, ListedImage image);
  // The kernel session's load of an image. Nothing when the other session's load of it came first.
  void KernelLoaded(ProcessInstance& process, ListedImage image);
  void Unloaded(ProcessInstance& process, std::uint64_t base);
  // The kernel session's unload of an image. The other session's record of it can come after:
  // UnloadPath has the path still, for the last kUnloads of them.
  void KernelUnloaded(ProcessInstance& process, std::uint64_t base);
  // The path of the image an unload of `base` ends; empty when it is not known.
  [[nodiscard]] std::wstring UnloadPath(const ProcessInstance& process, std::uint64_t base) const;
  // The image that holds `address` in `process`, or in the kernel for a kernel address.
  [[nodiscard]] const ModuleInfo* ModuleAt(const ProcessInstance& process,
                                           std::uint64_t address) const;

  // Of the lists that ModuleAt looks in.
  [[nodiscard]] ModuleVersions VersionsOf(const ProcessInstance& process) const noexcept {
    return {.user = process.modules.version(), .kernel = kernel_modules_.version()};
  }

  // Records were lost at `time`: a PID that had ended before it may be another process after it.
  void Gap(std::int64_t time) noexcept { gap_ = time; }

  [[nodiscard]] std::size_t size() const noexcept { return instances_.size(); }
  // Counts each map node as its value and kNodeBytes.
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;
  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  [[nodiscard]] std::uint64_t modules_refused() const noexcept { return modules_refused_; }

 private:
  static constexpr std::size_t kNodeBytes = 48;
  static constexpr std::size_t kUnloads = 64;

  struct Unload {
    std::uint32_t process = 0;  // Its id; 0 for a kernel image.
    std::uint64_t base = 0;
    std::wstring path{};
  };
  [[nodiscard]] static std::uint32_t OwnerOf(const ProcessInstance& process,
                                             std::uint64_t base) noexcept;

  // The newest instance of `pid`, or null.
  [[nodiscard]] ProcessInstance* Newest(std::uint32_t pid);
  [[nodiscard]] ProcessInstance* Find(std::uint32_t id);
  // `newest` or the one before it that ran at `time`; null when the PID's first began later.
  [[nodiscard]] ProcessInstance* RanAt(ProcessInstance* newest, std::int64_t time);
  // A new instance in the PID's chain, which is in start order.
  ProcessInstance& Create(std::uint32_t pid, std::int64_t start);
  // The instance a start record at `time` belongs to: one the other session's record, or an earlier
  // record of the PID, made, else a new one.
  ProcessInstance& StartedAt(const ProcessKey& key, std::int64_t time, Channel from);
  // Finds the instance that started `process`, when it is not known yet.
  void FindParent(ProcessInstance& process);
  void SetImage(ProcessInstance& process, std::wstring image);
  // Gives the process the image path `path` when it has that image's file name alone.
  void CompleteImage(ProcessInstance& process, std::wstring_view path);
  void End(ProcessInstance& process, std::int64_t time);
  void Trim(std::uint32_t keep);
  void Remove(std::uint32_t id);

  TrackerLimits limits_;
  std::int64_t join_window_;
  std::map<std::uint32_t, ProcessInstance> instances_;                // By id, so the oldest first.
  std::unordered_map<std::uint32_t, std::uint32_t> newest_;           // PID to id.
  std::unordered_map<std::uint32_t, std::uint32_t> evicted_running_;  // PID to id.
  std::deque<std::uint32_t> ended_;                                   // In the order they ended.
  ModuleList kernel_modules_;
  std::deque<Unload> unloads_;  // KernelUnloaded's, the newest last.
  std::uint32_t next_id_ = 1;
  std::uint64_t next_module_ = 1;
  std::size_t modules_ = 0;
  std::size_t text_bytes_ = 0;
  std::size_t module_text_bytes_ = 0;
  std::int64_t gap_ = kBeforeCapture;
  std::uint64_t evicted_ = 0;
  std::uint64_t modules_refused_ = 0;
};

}  // namespace qi::capture::detail
