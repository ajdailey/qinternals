// TokenAccounts: an account lookup that never returns does not hold a search or the shutdown.

#include "token_accounts.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <semaphore>
#include <span>
#include <stop_token>
#include <string>
#include <thread>

#include "qi/common/expected.h"
#include "qi/native/processes.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"

namespace qi::services {
namespace {

using std::chrono::milliseconds;

constexpr milliseconds kBound{5000};

// A lookup blocked as on an unreachable domain controller: Ctrl+C or a window close during the
// token names must still end within the join bound, with the token named by its SID.
TEST(TokenAccountsTest, AShutdownWithALookupBlockedEndsInTime) {
  const Result<native::UserSid> user = native::ProcessHandle::Current().User();
  ASSERT_TRUE(user);
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto release = std::make_shared<std::binary_semaphore>(0);
  const auto looking = std::make_shared<std::atomic<bool>>(false);
  const detail::TokenAccounts accounts(
      workers, [release, looking](std::span<const std::byte> /*sid*/) -> Result<std::wstring> {
        *looking = true;
        release->acquire();
        return std::wstring(L"MOCK\\user");
      });
  const names::AccountNameOf name_of = accounts.Callback();
  std::atomic<bool> answered{false};
  std::optional<std::wstring> name = L"not answered";
  static_cast<void>(
      workers.Submit(workers::Pool::kIo, L"token names", [&](const std::stop_token& stop) {
        name = name_of(*user, stop);
        answered = true;
      }));
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!*looking && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  ASSERT_TRUE(*looking);
  const auto started = std::chrono::steady_clock::now();
  workers.Shutdown(workers::Trigger::kCtrlC);
  EXPECT_LT(std::chrono::steady_clock::now() - started, workers::kDefaultJoinBound);
  EXPECT_TRUE(answered);
  EXPECT_EQ(name, std::nullopt);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  release->release();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

}  // namespace
}  // namespace qi::services
