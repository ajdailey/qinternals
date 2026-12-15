#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/native/handles.h"
#include "qi/native/probes.h"
#include "qi/snapshot/process_handle_cache.h"
#include "qi/snapshot/sources.h"

namespace qi::snapshot {

// One handle of the system handle table.
struct HandleRow {
  // create_time 0 when the process list lacks the PID, or lists it without one (Toolhelp32).
  ProcessKey process;
  bool listed = false;  // The process list holds the PID.
  std::uint64_t handle = 0;
  std::uint64_t object = 0;  // 0 where the system withholds kernel addresses.
  std::uint32_t access = 0;
  std::uint16_t type_index = 0;
  std::uint32_t attributes = 0;
};

// A process of the process list read after the handle table.
struct HandleProcess {
  ProcessKey key;
  std::wstring name;  // The image name; empty for Idle.
};

struct HandleSnapshot {
  std::vector<HandleRow> rows;           // By PID, then handle value.
  std::vector<HandleProcess> processes;  // By PID.
  std::chrono::system_clock::time_point taken;
  std::size_t buffer_bytes = 0;  // The handle table buffer.
};

// The process of `pid` in `snapshot`; null when the process list lacks it.
[[nodiscard]] const HandleProcess* FindHandleProcess(const HandleSnapshot& snapshot,
                                                     std::uint32_t pid);

// The system handle table.
class HandleTable {
 public:
  HandleTable() = default;
  HandleTable(const HandleTable&) = delete;
  HandleTable& operator=(const HandleTable&) = delete;
  HandleTable(HandleTable&&) = delete;
  HandleTable& operator=(HandleTable&&) = delete;
  virtual ~HandleTable() = default;

  [[nodiscard]] virtual Result<native::SystemHandleList> Read() = 0;
};

// NtQuerySystemInformation(SystemExtendedHandleInformation). `initial_buffer` is the first buffer
// size; a test passes 1 to force the growth path.
class NtHandleTable final : public HandleTable {
 public:
  explicit NtHandleTable(std::size_t initial_buffer = native::kDefaultHandleBuffer) noexcept
      : initial_buffer_(initial_buffer) {}
  [[nodiscard]] Result<native::SystemHandleList> Read() override;

 private:
  std::size_t initial_buffer_;
};

// Fails every Read with ERROR_NOT_SUPPORTED and the probe's reason.
class UnavailableHandleTable final : public HandleTable {
 public:
  explicit UnavailableHandleTable(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<native::SystemHandleList> Read() override;

 private:
  std::wstring reason_;
};

// NtHandleTable where the probe report lists the class 64 interface available.
[[nodiscard]] std::unique_ptr<HandleTable> ChooseHandleTable(const native::ProbeReport& report);

// Takes handle snapshots: the handle table, then the process list, whose create times key each
// row's process and whose names name it. A process started between the two reads has no rows; one
// that exited has rows not `listed`. Take may run on several threads at once, and ReleaseHandles
// beside it: it drops the handles the Toolhelp32 list opened through the cache.
class HandleSnapshotter {
 public:
  HandleSnapshotter(std::unique_ptr<HandleTable> table, std::unique_ptr<ProcessList> processes,
                    std::unique_ptr<ProcessOpener> opener);

  // Fails with the table's or the list's error, or ERROR_CANCELLED when `stop` is requested.
  [[nodiscard]] Result<std::shared_ptr<const HandleSnapshot>> Take(const std::stop_token& stop);
  void ReleaseHandles() { handles_.Clear(); }

 private:
  std::unique_ptr<HandleTable> table_;
  std::unique_ptr<ProcessList> processes_;
  ProcessHandleCache handles_;
};

}  // namespace qi::snapshot
