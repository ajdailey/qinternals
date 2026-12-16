// The feedback setting read below a private hive, and HKEY_LOCAL_MACHINE inside and after the
// redirect. Nothing is written to HKLM or HKCU.

#include "qi/native/kits_feedback.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>

#include "feedback_call.h"
#include "kits_feedback_redirect.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"

namespace qi::native {
namespace {

constexpr const wchar_t* kFirstKey = kKitsFeedbackKeys.front();
constexpr const wchar_t* kSecondKey = kKitsFeedbackKeys.back();

// An empty hive in a file of its own, mounted nowhere: only this handle reaches it.
class PrivateHive {
 public:
  PrivateHive() {
    const std::wstring file = (folder_.path() / L"mock.hiv").wstring();
    EXPECT_EQ(RegLoadAppKeyW(file.c_str(), root_.put(), KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0),
              ERROR_SUCCESS);
  }

  [[nodiscard]] HKEY root() const noexcept { return root_.get(); }

  // Makes the key; with `size` bytes at `data`, also its OptIn value.
  void Set(const wchar_t* path, DWORD type, const void* data, DWORD size) {
    wil::unique_hkey key;
    ASSERT_EQ(RegCreateKeyExW(root_.get(), path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, key.put(),
                              nullptr),
              ERROR_SUCCESS);
    if (data != nullptr) {
      ASSERT_EQ(RegSetValueExW(key.get(), L"OptIn", 0, type, static_cast<const BYTE*>(data), size),
                ERROR_SUCCESS);
    }
  }
  void SetNumber(const wchar_t* path, DWORD value) { Set(path, REG_DWORD, &value, sizeof(value)); }

 private:
  test_support::ScopedTempDir folder_;
  wil::unique_hkey root_;  // Closed first, which unloads the hive.
};

TEST(KitsFeedbackTest, OffWithoutTheKeysTheValueOrWithZero) {
  PrivateHive hive;
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOff) << "no key";
  hive.Set(kFirstKey, REG_NONE, nullptr, 0);
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOff) << "no value";
  hive.SetNumber(kFirstKey, 0);
  hive.SetNumber(kSecondKey, 0);
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOff) << "0 in both";
}

TEST(KitsFeedbackTest, OnWithEitherKeySet) {
  for (const wchar_t* path : kKitsFeedbackKeys) {
    PrivateHive hive;
    hive.SetNumber(path, 1);
    EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOn) << path;
  }
  PrivateHive hive;
  hive.SetNumber(kFirstKey, 0);
  hive.SetNumber(kSecondKey, 1);
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOn) << "0 in the first, 1 in the second";
}

TEST(KitsFeedbackTest, AnotherTypeOrSizeCountsAsOn) {
  constexpr std::uint64_t kWideZero = 0;
  constexpr std::uint16_t kEmptyText = 0;
  PrivateHive hive;
  hive.Set(kFirstKey, REG_QWORD, &kWideZero, sizeof(kWideZero));
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOn) << "REG_QWORD 0";
  hive.Set(kFirstKey, REG_SZ, &kEmptyText, sizeof(kEmptyText));
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOn) << "REG_SZ";
  hive.Set(kFirstKey, REG_DWORD, &kEmptyText, sizeof(kEmptyText));
  EXPECT_EQ(KitsFeedbackBelow(hive.root()), KitsFeedback::kOn) << "a REG_DWORD of 2 bytes";
}

[[nodiscard]] LSTATUS OpenLocalMachine(const wchar_t* path) {
  wil::unique_hkey key;
  return RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, key.put());
}

TEST(LocalMachineRedirectTest, HidesTheSettingUntilItEnds) {
  ASSERT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_SUCCESS);
  {
    const Result<LocalMachineRedirect> redirect = LocalMachineRedirect::Set();
    ASSERT_TRUE(redirect) << redirect.error().ToString();
    for (const wchar_t* path : kKitsFeedbackKeys) {
      EXPECT_EQ(OpenLocalMachine(path), ERROR_FILE_NOT_FOUND) << path;
    }
    EXPECT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_FILE_NOT_FOUND);
    EXPECT_EQ(QueryKitsFeedback(), KitsFeedback::kOff);
  }
  EXPECT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_SUCCESS);

  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  LSTATUS elsewhere = ERROR_GEN_FAILURE;
  std::binary_semaphore done{0};
  static_cast<void>(workers.Submit(workers::Pool::kIo, L"open",
                                   [&elsewhere, &done](const std::stop_token& /*stop*/) {
                                     elsewhere = OpenLocalMachine(L"SOFTWARE");
                                     done.release();
                                   }));
  done.acquire();
  EXPECT_EQ(elsewhere, ERROR_SUCCESS) << "another thread";
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// The call SymbolSession covers, with a mock in its place.
TEST(CallHidingFeedbackTest, TheRedirectIsOnDuringTheCallAndOffAfterIt) {
  LSTATUS inside = ERROR_GEN_FAILURE;
  const Result<void> done = CallHidingFeedback(KitsFeedback::kOn, &LocalMachineRedirect::Set,
                                               [&inside]() -> Result<void> {
                                                 inside = OpenLocalMachine(L"SOFTWARE");
                                                 return {};
                                               });
  EXPECT_TRUE(done);
  EXPECT_EQ(inside, ERROR_FILE_NOT_FOUND) << "the redirect was not on";
  EXPECT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_SUCCESS);
}

TEST(CallHidingFeedbackTest, AFailedCallEndsTheRedirectAndKeepsItsError) {
  const Error failure = Error::Win32(ERROR_INVALID_FUNCTION, L"mock call");
  const Result<void> done =
      CallHidingFeedback(KitsFeedback::kOn, &LocalMachineRedirect::Set,
                         [&failure]() -> Result<void> { return std::unexpected(failure); });
  ASSERT_FALSE(done);
  EXPECT_EQ(done.error(), failure);
  EXPECT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_SUCCESS);
}

TEST(CallHidingFeedbackTest, AFailedRedirectMeansNoCall) {
  const Error failure = Error::Win32(ERROR_ACCESS_DENIED, L"mock redirect");
  int calls = 0;
  const Result<void> done = CallHidingFeedback(
      KitsFeedback::kOn,
      [&failure]() -> Result<LocalMachineRedirect> { return std::unexpected(failure); },
      [&calls]() -> Result<void> {
        ++calls;
        return {};
      });
  ASSERT_FALSE(done);
  EXPECT_EQ(done.error(), failure);
  EXPECT_EQ(calls, 0);
}

TEST(CallHidingFeedbackTest, WithTheSettingOffNothingIsRedirected) {
  LSTATUS inside = ERROR_GEN_FAILURE;
  int redirects = 0;
  const Result<void> done = CallHidingFeedback(
      KitsFeedback::kOff,
      [&redirects] {
        ++redirects;
        return LocalMachineRedirect::Set();
      },
      [&inside]() -> Result<void> {
        inside = OpenLocalMachine(L"SOFTWARE");
        return {};
      });
  EXPECT_TRUE(done);
  EXPECT_EQ(inside, ERROR_SUCCESS);
  EXPECT_EQ(redirects, 0);
}

TEST(LocalMachineRedirectTest, AnExceptionRestoresIt) {
  EXPECT_THROW(
      {
        const Result<LocalMachineRedirect> redirect = LocalMachineRedirect::Set();
        EXPECT_TRUE(redirect);
        throw std::runtime_error("planted failure");
      },
      std::runtime_error);
  EXPECT_EQ(OpenLocalMachine(L"SOFTWARE"), ERROR_SUCCESS);
}

}  // namespace
}  // namespace qi::native
