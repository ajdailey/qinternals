#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>

namespace qi::capture::detail {

// Pairs the two sessions' events of one registry operation. The kernel session's has the key's
// control block, the manifest session's the key object, and neither has an id of the other. Both
// are written on the operation's thread within microseconds, in either order. Not thread-safe.
class OperationPairs {
 public:
  // The most time between a pair's two events. Past it the next operation of the thread is as near.
  static constexpr std::int64_t kReachMicroseconds = 50;
  // Events waiting; past it Full.
  static constexpr std::size_t kMostEvents = std::size_t{1} << 20;
  // The most events of a session looked at for one answer; past it there is none.
  static constexpr std::size_t kMostInReach = 256;

  struct Operation {
    std::int64_t time = 0;
    std::uint32_t tid = 0;
    std::uint8_t opcode = 0;  // etw::registry_op.
  };

  // `frequency`: performance counts per second.
  explicit OperationPairs(std::int64_t frequency);

  void AddKernel(const Operation& operation, std::uint64_t block) {
    Add(LineOf(operation, true), {.time = operation.time, .key = block});
  }
  // `object`: the key object; 0 when the kernel event has the block of another key.
  void AddManifest(const Operation& operation, std::uint64_t object) {
    Add(LineOf(operation, false), {.time = operation.time, .key = object});
  }

  struct Answer {
    std::uint64_t block = 0;
    // The operation or its kernel event was one of several alike. The answer rests on every event
    // within span() of the operation, and so do its neighbors' answers.
    bool several = false;
  };
  // The control block of a manifest operation that was added. All kernel events of its opcode and
  // thread within reach have that block, and all operations within reach of any of those are on one
  // key object. More kernel events than operations give none: some are of operations whose records
  // are missing. As many of another key as the operations, whose own events are missing, give that
  // key's block.
  [[nodiscard]] std::optional<Answer> BlockOf(const Operation& operation) const;
  // No operation before `time` is asked for any more.
  void Prune(std::int64_t time);
  [[nodiscard]] bool Full() const noexcept { return arrived_.size() >= kMostEvents; }
  void Clear();

  // kReachMicroseconds in performance counts.
  [[nodiscard]] std::int64_t reach() const noexcept { return reach_; }
  // How far from an operation the events of its answer lie: to a kernel event and back.
  [[nodiscard]] std::int64_t span() const noexcept { return 2 * reach_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  struct Event {
    std::int64_t time = 0;
    std::uint64_t key = 0;  // The kernel session's: the block. The manifest session's: the object.
  };
  struct Arrival {
    std::int64_t time = 0;
    std::uint64_t line = 0;
  };

  struct Range {
    std::int64_t from = 0;
    std::int64_t to = 0;  // Included.
  };
  // The events of one line in a range, when all have one key.
  struct Alike {
    const Event* first = nullptr;
    const Event* last = nullptr;
    std::size_t count = 0;
  };

  void Add(std::uint64_t line, const Event& event);
  // One session's events of a thread and an opcode.
  [[nodiscard]] static std::uint64_t LineOf(const Operation& operation, bool kernel) noexcept;
  // nullopt without an event, with two keys, or past kMostInReach.
  [[nodiscard]] std::optional<Alike> AllAlike(std::uint64_t line, const Range& range) const;

  std::int64_t reach_;
  std::unordered_map<std::uint64_t, std::deque<Event>> lines_;  // By LineOf, in time order.
  std::deque<Arrival> arrived_;
};

}  // namespace qi::capture::detail
