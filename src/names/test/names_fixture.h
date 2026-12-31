// Shared by the names tests: a probe report with the name interfaces available, and this
// process's handles found in a real handle snapshot.

#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

#include "qi/names/name_resolver.h"
#include "qi/native/probes.h"
#include "qi/native/processes.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"

namespace qi::names::test {

// The four name interfaces available, as RunProbes reports them on a supported build.
[[nodiscard]] inline native::ProbeReport AvailableReport() {
  native::ProbeReport report;
  for (const auto name : {native::kObjectTypesProbe, native::kObjectNameProbe,
                          native::kKeyNameProbe, native::kVolumeNameProbe}) {
    report.results.push_back(native::ProbeResult{.interface_name = std::wstring(name),
                                                 .status = native::ProbeStatus::kAvailable,
                                                 .reason = {}});
  }
  return report;
}

[[nodiscard]] inline std::shared_ptr<const snapshot::HandleSnapshot> TakeSnapshot() {
  snapshot::HandleSnapshotter snapshotter(std::make_unique<snapshot::NtHandleTable>(),
                                          std::make_unique<snapshot::NtProcessList>(),
                                          std::make_unique<snapshot::NativeProcessOpener>());
  Result<std::shared_ptr<const snapshot::HandleSnapshot>> taken =
      snapshotter.Take(std::stop_token());
  if (!taken) {
    ADD_FAILURE() << taken.error().ToString();
    return std::make_shared<const snapshot::HandleSnapshot>();
  }
  return *std::move(taken);
}

// This process's `handle` in `snapshot`; nullopt when the snapshot lacks it.
[[nodiscard]] inline std::optional<HandleRef> RefOf(const snapshot::HandleSnapshot& snapshot,
                                                    HANDLE handle) {
  const auto value = std::bit_cast<std::uintptr_t>(handle);
  const auto row = std::ranges::find_if(snapshot.rows, [value](const snapshot::HandleRow& row) {
    return row.process.pid == GetCurrentProcessId() && row.handle == value;
  });
  if (row == snapshot.rows.end()) {
    return std::nullopt;
  }
  return HandleRef{.process = row->process,
                   .listed = row->listed,
                   .handle = row->handle,
                   .type_index = row->type_index,
                   .object = row->object};
}

// The snapshot's image names, as the service gives them to the resolver.
[[nodiscard]] inline ProcessNameOf NamesOf(std::shared_ptr<const snapshot::HandleSnapshot> taken) {
  return [taken = std::move(taken)](std::uint32_t pid) {
    const snapshot::HandleProcess* process = snapshot::FindHandleProcess(*taken, pid);
    return process != nullptr ? process->name : std::wstring();
  };
}

// Account names looked up on the calling thread: the tests resolve local SIDs only.
[[nodiscard]] inline AccountNameOf LocalAccounts() {
  return [](const native::UserSid& sid,
            const std::stop_token& /*stop*/) -> std::optional<std::wstring> {
    Result<std::wstring> name = native::AccountNameOfSid(sid.binary);
    return name ? std::optional<std::wstring>(*std::move(name)) : std::nullopt;
  };
}

}  // namespace qi::names::test
