#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace qi::test_support {

// The names of this process's threads that start with "qi-". Fails the test (ADD_FAILURE) when
// the thread list cannot be read.
[[nodiscard]] std::vector<std::wstring> QiThreadNames();

// Polls QiThreadNames until it is empty or `bound` passes, and returns the last list: a joined
// thread can stay in the system's thread list for a moment after its handle closes.
[[nodiscard]] std::vector<std::wstring> QiThreadsAfter(std::chrono::milliseconds bound);

}  // namespace qi::test_support
