// This process's capture sessions, for the admin tests.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/etw/session.h"
#include "qi/etw/session_name.h"
#include "qi/native/etw_calls.h"

namespace qi::capture::test {

[[nodiscard]] inline std::vector<std::wstring> OwnSessions() {
  const Result<ProcessKey> self = etw::ThisProcessKey();
  const Result<std::vector<std::wstring>> names = native::ListSessionNames();
  EXPECT_TRUE(self.has_value() && names.has_value());
  std::vector<std::wstring> own;
  if (self && names) {
    for (const std::wstring& kind :
         {std::wstring(L"capture"), std::wstring(L"kernel"), std::wstring(L"keys")}) {
      if (std::ranges::contains(*names, etw::SessionName(kind, *self))) {
        own.push_back(etw::SessionName(kind, *self));
      }
    }
  }
  return own;
}

// Polls until this process has no capture session, or the bound passes.
[[nodiscard]] inline bool NoOwnSessionAfter(std::chrono::milliseconds bound) {
  constexpr std::chrono::milliseconds kPoll{50};
  const auto deadline = std::chrono::steady_clock::now() + bound;
  while (!OwnSessions().empty() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kPoll);
  }
  return OwnSessions().empty();
}

}  // namespace qi::capture::test
