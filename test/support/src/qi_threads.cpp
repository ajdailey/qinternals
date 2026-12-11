#include "qi/test_support/qi_threads.h"

#include <gtest/gtest.h>

#include <thread>

#include "qi/native/threads.h"

namespace qi::test_support {

std::vector<std::wstring> QiThreadNames() {
  const Result<std::vector<native::ThreadEntry>> threads = native::ListThisProcessThreads();
  if (!threads) {
    ADD_FAILURE() << "thread list: " << ::testing::PrintToString(threads.error().ToString());
    return {};
  }
  std::vector<std::wstring> names;
  for (const native::ThreadEntry& thread : *threads) {
    if (thread.name.starts_with(L"qi-")) {
      names.push_back(thread.name);
    }
  }
  return names;
}

std::vector<std::wstring> QiThreadsAfter(std::chrono::milliseconds bound) {
  const auto deadline = std::chrono::steady_clock::now() + bound;
  for (;;) {
    std::vector<std::wstring> names = QiThreadNames();
    if (names.empty() || std::chrono::steady_clock::now() >= deadline) {
      return names;
    }
    std::this_thread::yield();
  }
}

}  // namespace qi::test_support
