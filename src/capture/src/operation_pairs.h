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

  struct Operation {
    std::int64_t time = 0;
    std::uint32_t tid = 0;
    std::uint8_t opcode = 0;  // etw::registry_op.
  };

  // `frequency`: performance counts per second.
  explicit OperationPairs(std::int64_t frequency);

  void AddKernel(const Operation& operation, std::uint64_t block) { Add(operation, block); }
  void AddManifest(const Operation& operation) { Add(operation, kNoBlock); }
  // The control block of a manifest operation that was added: the kernel event of its opcode and
  // thread within reach, when it is the only one and the operation the only one within its reach.
  [[nodiscard]] std::optional<std::uint64_t> BlockOf(const Operation& operation) const;
  // No operation before `time` is asked for any more.
  void Prune(std::int64_t time);
  [[nodiscard]] bool Full() const noexcept { return arrived_.size() >= kMostEvents; }
  void Clear();

  // kReachMicroseconds in performance counts.
  [[nodiscard]] std::int64_t reach() const noexcept { return reach_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept;

 private:
  static constexpr std::uint64_t kNoBlock = 0;  // The manifest session's event.

  struct Event {
    std::int64_t time = 0;
    std::uint64_t block = kNoBlock;
  };
  struct Arrival {
    std::int64_t time = 0;
    std::uint64_t line = 0;
  };

  void Add(const Operation& operation, std::uint64_t block);
  // One session's events of a thread and an opcode.
  [[nodiscard]] static std::uint64_t LineOf(const Operation& operation, bool kernel) noexcept;
  // That session's event within reach of `operation`; null without one, or with several.
  [[nodiscard]] const Event* OnlyOne(const Operation& operation, bool kernel) const;

  std::int64_t reach_;
  std::unordered_map<std::uint64_t, std::deque<Event>> lines_;  // By LineOf, in time order.
  std::deque<Arrival> arrived_;
};

}  // namespace qi::capture::detail
