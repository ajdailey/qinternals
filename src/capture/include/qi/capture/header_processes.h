#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "qi/capture/raw_record.h"
#include "qi/native/etw_calls.h"

namespace qi::capture {

// How often the process in an event's header, which Windows sets, is the one the event's own data
// names. Every event is kept: a kernel provider can log one process's event in another's context.
// Count runs on the consumer's thread, Text on any.
class HeaderProcesses {
 public:
  // A process start is compared by its parent, a file operation by its thread, the rest of
  // Kernel-Process and Kernel-Network by their process. A record of another operation carries no
  // process or thread of its own and is not counted.
  void Count(const native::EtwEvent& event, const RawRecord& record) noexcept;

  // The counts of each kind of event that came; empty without any.
  [[nodiscard]] std::wstring Text() const;

 private:
  struct Counts {
    std::atomic<std::uint64_t> as_named = 0;
    std::atomic<std::uint64_t> system = 0;  // Not as named, and in System or at idle.
    std::atomic<std::uint64_t> another = 0;
  };
  static constexpr std::size_t kKinds = 8;

  std::array<Counts, kKinds> counts_;
};

}  // namespace qi::capture
