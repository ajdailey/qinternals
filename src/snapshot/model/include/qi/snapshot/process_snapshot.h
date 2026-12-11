#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/values.h"

namespace qi::snapshot {

// Columns whose value needs a query beside the process list: through a process handle, or of the
// service manager (kServices). Every other field of a ProcessRow comes from the process list.
enum class Column : std::uint8_t {
  kUser,        // The token's user: SID from the cached handle, account name looked up per SID.
  kImagePath,   // The executable's full path, read once per process.
  kGuiObjects,  // GDI and USER object counts, read each snapshot (GuiResources, gui_resources.h).
  kJob,         // Whether it is in a job, read each snapshot: a process can join one later.
  kPackage,     // Its package full name, read once per process.
  kProtection,  // Its protection level, read once per process.
  kServices,    // The services it hosts: one read of every service each snapshot (ServiceList).
};

class ColumnSet {
 public:
  constexpr ColumnSet() noexcept = default;
  [[nodiscard]] constexpr ColumnSet With(Column column) const noexcept {
    ColumnSet set = *this;
    set.bits_ |= Bit(column);
    return set;
  }
  [[nodiscard]] constexpr bool Has(Column column) const noexcept {
    return (bits_ & Bit(column)) != 0;
  }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits_ == 0; }
  [[nodiscard]] constexpr ColumnSet Without(Column column) const noexcept {
    ColumnSet set = *this;
    set.bits_ &= ~Bit(column);
    return set;
  }
  // The columns of either set.
  [[nodiscard]] constexpr ColumnSet Or(ColumnSet other) const noexcept {
    ColumnSet set = *this;
    set.bits_ |= other.bits_;
    return set;
  }

  friend constexpr bool operator==(const ColumnSet&, const ColumnSet&) noexcept = default;

 private:
  [[nodiscard]] static constexpr std::uint32_t Bit(Column column) noexcept {
    return std::uint32_t{1} << static_cast<unsigned>(column);
  }
  std::uint32_t bits_ = 0;
};

// The rows that are not ordinary processes. Their names are the presentation's.
enum class RowKind : std::uint8_t {
  kProcess,
  kIdle,        // PID 0: the idle threads' time.
  kSystem,      // PID 4.
  kInterrupts,  // Synthetic: DPC and interrupt time of every processor, under System.
};

inline constexpr std::uint32_t kIdlePid = 0;
inline constexpr std::uint32_t kSystemPid = 4;
// No process has this PID: process IDs are multiples of 4 (handle-table indexes; not documented).
inline constexpr std::uint32_t kInterruptsPid = std::numeric_limits<std::uint32_t>::max();

struct InterruptCounts {
  std::uint64_t interrupts = 0;
  std::uint64_t dpcs = 0;

  friend bool operator==(const InterruptCounts&, const InterruptCounts&) = default;
};

struct UserAccount {
  std::wstring sid;  // S-1-...
  // "DOMAIN\user"; nullopt while the lookup is pending, an error when it failed.
  std::optional<Result<std::wstring>> name;

  friend bool operator==(const UserAccount&, const UserAccount&) = default;
};

// GetGuiResources' counts of one process.
struct GuiObjectCounts {
  std::uint32_t gdi = 0;
  std::uint32_t user = 0;

  friend bool operator==(const GuiObjectCounts&, const GuiObjectCounts&) = default;
};

// One row of the process snapshot. A counter is nullopt where the process list could not read
// it: the Toolhelp32 list reads counters through the process's handle and has no private working
// set, virtual size, session or base priority (sources.h).
struct ProcessRow {
  // create_time is 0 when the process list gives none and the process could not be opened.
  ProcessKey key;
  RowKind kind = RowKind::kProcess;
  std::wstring name;  // The image file name; empty for kIdle and kInterrupts.
  std::uint32_t parent_pid = 0;
  // The row of parent_pid when that process was created no later than this one; nullopt when
  // the creator has exited (its PID may be reused by a later process) or either create time is 0,
  // except that a parent PID of 4 always links to System.
  std::optional<ProcessKey> parent;
  std::uint32_t thread_count = 0;
  std::optional<std::uint32_t> session_id;
  std::optional<std::uint32_t> handle_count;
  std::optional<std::int32_t> base_priority;
  std::optional<std::uint64_t> kernel_time;  // 100 ns units.
  std::optional<std::uint64_t> user_time;
  std::optional<std::uint64_t> page_faults;
  std::optional<std::uint64_t> working_set;  // Bytes.
  std::optional<std::uint64_t> peak_working_set;
  std::optional<std::uint64_t> private_working_set;
  std::optional<std::uint64_t> private_bytes;
  std::optional<std::uint64_t> virtual_size;
  std::optional<native::IoCounters> io;
  // Every thread waits, suspended (class 5 thread records); nullopt from the Toolhelp32 list.
  std::optional<bool> suspended;
  // Deltas against the previous snapshot: nullopt when the process was not in it (the first
  // snapshot, a new process), no time passed, or either snapshot lacks the counter.
  std::optional<double> cpu_percent;  // Of every logical processor: 100 is all of them busy.
  std::optional<std::uint64_t> io_bytes_per_second;  // Read, write and other.
  std::optional<InterruptCounts> interrupts;         // kInterrupts only.
  // Why the process could not be opened for a requested column: every requested column but
  // `services` then holds this error. ERROR_INVALID_PARAMETER here means that it exited or that its
  // PID was reused.
  std::optional<Error> open_error;
  // Requested columns: nullopt when not requested and on the Idle and Interrupts rows, an error
  // when the process could not be read.
  std::optional<Result<UserAccount>> user;
  std::optional<Result<std::wstring>> image_path;  // Win32 form.
  std::optional<Result<GuiObjectCounts>> gui_objects;
  std::optional<Result<bool>> in_job;
  std::optional<Result<std::wstring>> package;  // Empty for a process without a package.
  std::optional<Result<native::ProtectionLevel>> protection;
  // Their names, sorted; empty for a process that hosts none. Read without opening the process.
  std::optional<Result<std::vector<std::wstring>>> services;

  friend bool operator==(const ProcessRow&, const ProcessRow&) = default;
};

struct ProcessSnapshot {
  std::chrono::steady_clock::time_point taken;
  std::vector<ProcessRow> rows;  // Sorted by key.

  // The row of `key`; null when absent.
  [[nodiscard]] const ProcessRow* Find(const ProcessKey& key) const noexcept;
};

struct ProcessDiff {
  std::vector<ProcessKey> added;    // In next only.
  std::vector<ProcessKey> exited;   // In prev only.
  std::vector<ProcessKey> changed;  // In both, with any field different: the rows to repaint.
};

// Each list sorted by key.
[[nodiscard]] ProcessDiff Diff(const ProcessSnapshot& prev, const ProcessSnapshot& next);

}  // namespace qi::snapshot
