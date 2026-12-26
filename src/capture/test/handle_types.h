// This process's handles by object type, for the capture admin test's leak checks.

#pragma once

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

#include "qi/common/expected.h"
#include "qi/names/type_table.h"
#include "qi/native/handles.h"
#include "qi/snapshot/handle_snapshotter.h"
#include "qi/snapshot/sources.h"

namespace qi::capture::test {

// This process's rows of the handle table.
[[nodiscard]] inline std::vector<snapshot::HandleRow> OwnHandles() {
  snapshot::HandleSnapshotter snapshotter(std::make_unique<snapshot::NtHandleTable>(),
                                          std::make_unique<snapshot::NtProcessList>(),
                                          std::make_unique<snapshot::NativeProcessOpener>());
  const Result<std::shared_ptr<const snapshot::HandleSnapshot>> taken =
      snapshotter.Take(std::stop_token());
  snapshotter.ReleaseHandles();
  EXPECT_TRUE(taken.has_value());
  std::vector<snapshot::HandleRow> own;
  if (taken) {
    const auto self = static_cast<std::uint32_t>(GetCurrentProcessId());
    std::ranges::copy_if(
        (*taken)->rows, std::back_inserter(own),
        [self](const snapshot::HandleRow& row) { return row.process.pid == self; });
  }
  return own;
}

// This process's open handles by object type name.
[[nodiscard]] inline std::map<std::wstring, std::int64_t> HandlesByType() {
  const Result<std::vector<native::ObjectType>> types = native::QueryObjectTypes();
  EXPECT_TRUE(types.has_value());
  std::map<std::wstring, std::int64_t> counts;
  if (types) {
    const names::TypeTable table(*types);
    for (const snapshot::HandleRow& row : OwnHandles()) {
      ++counts[std::wstring(table.Name(row.type_index))];
    }
  }
  return counts;
}

// The change since `before` as "<type> <+n or -n>, ..." ; "none" without one.
[[nodiscard]] inline std::wstring HandleChanges(
    const std::map<std::wstring, std::int64_t>& before) {
  std::map<std::wstring, std::int64_t> changes = HandlesByType();
  for (const auto& [type, count] : before) {
    changes[type] -= count;
  }
  std::wstring text;
  for (const auto& [type, change] : changes) {
    if (change != 0) {
      text += std::format(L"{}{} {:+}", text.empty() ? L"" : L", ", type, change);
    }
  }
  return text.empty() ? L"none" : text;
}

}  // namespace qi::capture::test
