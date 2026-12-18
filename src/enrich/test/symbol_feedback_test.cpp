// Sessions opened with the Windows Kits feedback setting hidden from dbghelp.dll, whatever this
// machine's setting is.

#include <gtest/gtest.h>
#include <windows.h>
// These need windows.h first.
#include <evntprov.h>
#include <evntrace.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "qi/enrich/symbol_engine.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/symbols.h"
#include "qi/native/testing/load_observer.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

[[nodiscard]] bool LocalMachineIsReal() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
    return false;
  }
  static_cast<void>(RegCloseKey(key));
  return true;
}

// How many registrations of the event provider this process holds (EnumerateTraceGuidsEx).
[[nodiscard]] std::size_t Registrations(const GUID& provider) {
  constexpr ULONG kBytes = 64 * 1024;
  std::vector<std::byte> reply(kBytes);
  GUID id = provider;
  ULONG length = 0;
  const ULONG status =
      EnumerateTraceGuidsEx(TraceGuidQueryInfo, &id, sizeof(id), reply.data(), kBytes, &length);
  if (status == ERROR_WMI_GUID_NOT_FOUND) {
    return 0;
  }
  EXPECT_EQ(status, static_cast<ULONG>(ERROR_SUCCESS));
  TRACE_GUID_INFO info{};
  std::memcpy(&info, reply.data(), sizeof(info));
  std::size_t count = 0;
  std::size_t offset = sizeof(info);
  for (ULONG i = 0; i < info.InstanceCount; ++i) {
    TRACE_PROVIDER_INSTANCE_INFO instance{};
    if (offset + sizeof(instance) > reply.size()) {
      ADD_FAILURE() << "a cut reply";
      break;
    }
    std::memcpy(&instance, &reply.at(offset), sizeof(instance));
    if (instance.Pid == GetCurrentProcessId()) {
      ++count;
    }
    offset += instance.NextOffset;
  }
  return count;
}

TEST(SymbolFeedbackTest, RegistrationsFindsAProviderOfThisProcess) {
  constexpr GUID kMock{.Data1 = 0x0e51a2c4,
                       .Data2 = 0x7d1b,
                       .Data3 = 0x4c53,
                       .Data4 = {0x9a, 0x3e, 0x5b, 0x60, 0x71, 0x82, 0x93, 0xa4}};
  EXPECT_EQ(Registrations(kMock), 0U);
  REGHANDLE handle = 0;
  ASSERT_EQ(EventRegister(&kMock, nullptr, nullptr, &handle), static_cast<ULONG>(ERROR_SUCCESS));
  EXPECT_EQ(Registrations(kMock), 1U);
  EXPECT_EQ(EventUnregister(handle), static_cast<ULONG>(ERROR_SUCCESS));
}

// The feedback setting hidden, whatever this machine's is: lookups work, and dbghelp.dll's feedback
// provider is not registered.
TEST(SymbolFeedbackTest, ASessionWithTheFeedbackSettingHiddenNamesAnAddress) {
  constexpr GUID kFeedback{.Data1 = 0xf2e3b31b,
                           .Data2 = 0x57b4,
                           .Data3 = 0x5003,
                           .Data4 = {0x40, 0x59, 0x47, 0x0d, 0x58, 0x64, 0x6d, 0xa4}};
  Harness harness(
      native::SymbolSession::Open(ProgramFolder().wstring(), native::KitsFeedback::kOn));
  EXPECT_TRUE(LocalMachineIsReal());
  EXPECT_EQ(harness.log().Count(L"INFO the Windows Kits feedback setting is on"), 1U);
  const auto found = harness.Find(TargetQuery());
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, native::SymbolSource::kPdb);
  EXPECT_EQ(found->name, kTargetName);
  EXPECT_EQ(Registrations(kFeedback), 0U);
}

// HKLM at every DLL load, the symbol DLLs' and any other, and after an Open that fails.
TEST(SymbolFeedbackTest, TheRedirectCoversNeitherTheLoadsNorAFailedOpen) {
  std::vector<std::wstring> seen;
  std::vector<std::wstring> redirected;
  {
    const auto observer = native::testing::LoadObserver::Watch([&](std::wstring_view name) {
      seen.emplace_back(name);
      if (!LocalMachineIsReal()) {
        redirected.emplace_back(name);
      }
    });
    ASSERT_TRUE(observer) << observer.error().ToString();
    const auto session =
        native::SymbolSession::Open(ProgramFolder().wstring(), native::KitsFeedback::kOn);
    ASSERT_TRUE(session) << session.error().ToString();
  }
  EXPECT_EQ(redirected, std::vector<std::wstring>{}) << "loaded while HKLM was redirected";
  EXPECT_TRUE(std::ranges::contains(seen, native::kMsDiaFile));
  EXPECT_FALSE(std::ranges::contains(seen, std::wstring_view(L"symsrv.dll")));
  EXPECT_TRUE(LocalMachineIsReal());

  const test_support::ScopedTempDir empty;
  EXPECT_FALSE(native::SymbolSession::Open(empty.path().wstring(), native::KitsFeedback::kOn));
  EXPECT_TRUE(LocalMachineIsReal());
}

// The setting read again once threads run: on, it cannot be hidden, so nothing is opened.
TEST(SymbolFeedbackTest, ALateSessionOpensOnlyWithTheSettingOff) {
  const auto refused = OpenLateSession(native::KitsFeedback::kOn);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_STATE));
  EXPECT_TRUE(refused.error().operation().contains(L"feedback setting"));
  const auto opened = OpenLateSession(native::KitsFeedback::kOff);
  ASSERT_TRUE(opened) << opened.error().ToString();
  EXPECT_FALSE(opened->feedback_hidden());
}

}  // namespace
}  // namespace qi::enrich
