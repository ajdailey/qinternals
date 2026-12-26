#pragma once

// clang-format off
#include <windows.h>  // First: commctrl.h needs its types.
#include <commctrl.h>
// clang-format on

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#include "qi/common/expected.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/services/counters.h"
#include "qi/services/verdict_text.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/snapshot/process_activity.h"
#include "qi/snapshot/process_snapshot.h"
#include "qi/ui/ui_resource_ids.h"

namespace qi::ui {

// One list column: its header and its alignment (LVCFMT_*). The first column is left-aligned
// whatever its format.
struct ProcessListColumn {
  snapshot::ProcessColumn column;
  int title;
  int format;
};
// Every column the tab offers, in ProcessColumn order.
inline constexpr std::array<ProcessListColumn, snapshot::kProcessColumnCount> kProcessColumns{{
    {.column = snapshot::ProcessColumn::kName, .title = IDS_COLUMN_NAME, .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kPid, .title = IDS_COLUMN_PID, .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kCpu, .title = IDS_COLUMN_CPU, .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kPrivateBytes,
     .title = IDS_COLUMN_PRIVATE_BYTES,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kWorkingSet,
     .title = IDS_COLUMN_WORKING_SET,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kIo, .title = IDS_COLUMN_IO, .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kUser, .title = IDS_COLUMN_USER, .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kGdiObjects,
     .title = IDS_COLUMN_GDI_OBJECTS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kUserObjects,
     .title = IDS_COLUMN_USER_OBJECTS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kDescription,
     .title = IDS_COLUMN_DESCRIPTION,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kCompany,
     .title = IDS_COLUMN_COMPANY,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kVersion,
     .title = IDS_COLUMN_VERSION,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kSigner, .title = IDS_COLUMN_SIGNER, .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kImagePath,
     .title = IDS_COLUMN_IMAGE_PATH,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kStartTime,
     .title = IDS_COLUMN_START_TIME,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kParentPid,
     .title = IDS_COLUMN_PARENT_PID,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kThreads,
     .title = IDS_COLUMN_THREADS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kHandles,
     .title = IDS_COLUMN_HANDLES,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kSession,
     .title = IDS_COLUMN_SESSION,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kBasePriority,
     .title = IDS_COLUMN_BASE_PRIORITY,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kKernelTime,
     .title = IDS_COLUMN_KERNEL_TIME,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kUserTime,
     .title = IDS_COLUMN_USER_TIME,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kPageFaults,
     .title = IDS_COLUMN_PAGE_FAULTS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kPeakWorkingSet,
     .title = IDS_COLUMN_PEAK_WORKING_SET,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kPrivateWorkingSet,
     .title = IDS_COLUMN_PRIVATE_WORKING_SET,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kVirtualSize,
     .title = IDS_COLUMN_VIRTUAL_SIZE,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kReadOperations,
     .title = IDS_COLUMN_READ_OPERATIONS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kWriteOperations,
     .title = IDS_COLUMN_WRITE_OPERATIONS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kOtherOperations,
     .title = IDS_COLUMN_OTHER_OPERATIONS,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kReadBytes,
     .title = IDS_COLUMN_READ_BYTES,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kWriteBytes,
     .title = IDS_COLUMN_WRITE_BYTES,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kOtherBytes,
     .title = IDS_COLUMN_OTHER_BYTES,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kJob, .title = IDS_COLUMN_JOB, .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kPackage,
     .title = IDS_COLUMN_PACKAGE,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kProtection,
     .title = IDS_COLUMN_PROTECTION,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kServices,
     .title = IDS_COLUMN_SERVICES,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kSuspended,
     .title = IDS_COLUMN_SUSPENDED,
     .format = LVCFMT_LEFT},
    {.column = snapshot::ProcessColumn::kMemoryPercent,
     .title = IDS_COLUMN_MEMORY_PERCENT,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kNetwork,
     .title = IDS_COLUMN_NETWORK,
     .format = LVCFMT_RIGHT},
    {.column = snapshot::ProcessColumn::kDisk, .title = IDS_COLUMN_DISK, .format = LVCFMT_RIGHT},
}};
[[nodiscard]] inline const ProcessListColumn& ListColumnOf(snapshot::ProcessColumn column) {
  return kProcessColumns.at(static_cast<std::size_t>(column));
}

// The patterns of a size; {} is the number.
struct SizeWords {
  std::wstring kib;
  std::wstring mib;
  std::wstring gib;

  [[nodiscard]] static SizeWords Load();
};
// Bytes as whole KiB, rounded up so that only 0 reads 0, then MiB and GiB with one decimal.
[[nodiscard]] std::wstring SizeText(std::uint64_t bytes, const SizeWords& words);

// `time` in local time as 08:14:02; blank when it cannot be converted.
[[nodiscard]] std::wstring TimeOfDayText(std::chrono::system_clock::time_point time);

// services::LoadVerdictWords, with empty words when it fails.
[[nodiscard]] services::VerdictWords LoadVerdicts();

// The string-table words of the process list's cells; {} is a std::format field.
struct CellWords {
  snapshot::PseudoRowNames names;
  std::wstring access_denied;
  std::wstring exited;
  std::wstring other_session;  // GUI counts of a process in another session.
  std::wstring
      unavailable;      // Read by no source here: no GUI counts, a counter without its process.
  std::wstring failed;  // {}: the error code.
  std::wstring below_tenth;  // A CPU share above 0 that rounds to 0.0.
  SizeWords sizes;
  std::wstring yes;
  std::wstring state_unknown;  // {}: the reason.
  // The highlight categories in order, and the protection levels from 0 up.
  std::array<std::wstring, snapshot::kHighlightCategories.size()> categories;
  std::array<std::wstring, static_cast<std::size_t>(native::ProtectionLevel::kApp) + 1> protections;

  services::VerdictWords verdict;
  // Why Verified Signer is empty: the option is off, the check runs or was stopped, or the image
  // path was not read ({}: why).
  std::wstring signatures_off;
  std::wstring signature_checking;
  std::wstring signature_stopped;
  std::wstring file_unread;
  std::array<std::wstring, enrich::kPackedRuleCount> packed_rules;  // {}: the section.
  // The Network and Disk columns: a rate in megabits, and in megabytes, per second ({}: the
  // number), and why there is none.
  std::wstring mbps;
  std::wstring mb_per_second;
  std::wstring counters_administrator;
  std::wstring counters_unavailable;

  [[nodiscard]] static CellWords Load();
};

// What a row's cells read beside the row.
struct ProcessCellSource {
  const enrich::FileFacts* file = nullptr;  // What was checked of its file; null: nothing yet.
  std::uint64_t physical_bytes = 0;         // Memory %'s 100 percent; 0 leaves it blank.
  services::CounterStatus traffic_status = services::CounterStatus::kOff;
  const snapshot::ProcessTraffic* traffic = nullptr;  // Null: no counts yet.
  services::CounterStatus disk_status = services::CounterStatus::kOff;
  const snapshot::ProcessDisk* disk = nullptr;  // Likewise.
};

// The text of `row`'s cell in `column`. A CPU, I/O, network or disk rate of 0, or not known yet
// (the first snapshot, a new process), is blank, and so is what a pseudo row has no value for; a
// value whose query failed is the reason. The columns of the file are blank until `source` has its
// facts. Memory % has one decimal. The Network column is the send plus receive rate in Mbps
// (10^6 bit/s) and Disk the read plus write rate in MB/s (2^20 bytes), or the reason
// services::CounterCellOf gives, blank while the session is off or starting.
[[nodiscard]] std::wstring CellText(const snapshot::ProcessRow& row, snapshot::ProcessColumn column,
                                    const CellWords& words, const ProcessCellSource& source = {});

// `category`'s word; empty for kNone.
[[nodiscard]] std::wstring CategoryWord(snapshot::HighlightCategory category,
                                        const CellWords& words);
// The rule and the section of a packer sign, as "may be packed: ...".
[[nodiscard]] std::wstring PackedText(const enrich::PackedSign& sign, const CellWords& words);
// Why a value that `highlights` classifies `row` by was not read; empty when each one was.
// `dot_net` is whether the process runs .NET, null when not checked, and `file` as CellText's.
[[nodiscard]] std::wstring StateReason(const snapshot::ProcessRow& row,
                                       const snapshot::HighlightPalette& highlights,
                                       const CellWords& words,
                                       const Result<bool>* dot_net = nullptr,
                                       const enrich::FileFacts* file = nullptr);

}  // namespace qi::ui
