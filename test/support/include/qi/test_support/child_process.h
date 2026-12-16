#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "qi/common/expected.h"

namespace qi::test_support {

struct ChildOutcome {
  std::uint32_t exit_code = 0;
  std::string output;  // stdout and stderr, as written.
  // steady_clock when the parent saw the child end: steady_clock reads the same counter in
  // every process (QueryPerformanceCounter).
  std::chrono::steady_clock::time_point ended;
};

// Runs this test executable again with `arguments` (for example a --gtest_filter naming one
// DISABLED_ test and --gtest_also_run_disabled_tests), without a console window, stdout and
// stderr on one pipe, and inheriting only that pipe (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). Reads the
// output until the child ends. Past `bound` the child is terminated and the call fails with
// ERROR_TIMEOUT.
[[nodiscard]] Result<ChildOutcome> RunThisExecutable(std::wstring_view arguments,
                                                     std::chrono::milliseconds bound);

// RunThisExecutable for the executable at `image`: a copy of this one in another folder.
[[nodiscard]] Result<ChildOutcome> RunExecutable(const std::wstring& image,
                                                 std::wstring_view arguments,
                                                 std::chrono::milliseconds bound);

// The arguments that run the disabled test `suite.DISABLED_name` alone.
[[nodiscard]] std::wstring DisabledTestArguments(std::wstring_view suite, std::wstring_view name);

}  // namespace qi::test_support
