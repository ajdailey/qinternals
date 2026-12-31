// The DbgHelp session of the symbol helper, opened in this process with the Windows Kits feedback
// setting hidden from dbghelp.dll, whatever this machine's setting is: which copies of the DLLs
// load with others planted in the program's and the current folder and on PATH, and what is left
// after.

#include "symbol_session.h"

#include <gtest/gtest.h>
#include <windows.h>
// These need windows.h first.
#include <evntprov.h>
#include <evntrace.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qi/native/kits_feedback.h"
#include "qi/native/loader_rules.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/load_observer.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/native/text.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"

namespace qi::native {
namespace {

namespace fs = std::filesystem;
using native::testing::LoadAs;
using native::testing::LoadedModule;
using test_support::ValueOf;

constexpr std::chrono::milliseconds kBound{60000};

[[nodiscard]] fs::path ProgramFolder() {
  return ValueOf(ExecutableFolder()).value_or(std::wstring());
}

// The DLLs a session loads. symsrv.dll is never one, wherever it lies.
constexpr std::array<std::wstring_view, 2> kSymbolDlls{kDbgHelpFile, kMsDiaFile};
constexpr std::array<std::wstring_view, 3> kWatchedDlls{kDbgHelpFile, kMsDiaFile, L"symsrv.dll"};

// The paths of the modules loaded in this process under a symbol DLL's name, sorted. The
// AddressSanitizer runtime loads dbghelp.dll, and msdia140.dll stays loaded after a lookup.
[[nodiscard]] std::vector<std::wstring> LoadedSymbolDlls() {
  constexpr std::size_t kMaxModules = 1024;
  std::vector<HMODULE> modules(kMaxModules);
  DWORD bytes = 0;
  EXPECT_NE(K32EnumProcessModules(GetCurrentProcess(), modules.data(),
                                  static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &bytes),
            0);
  modules.resize(std::min<std::size_t>(bytes / sizeof(HMODULE), kMaxModules));
  std::vector<std::wstring> paths;
  for (const HMODULE module : modules) {
    std::wstring path(MAX_PATH * 2, L'\0');
    path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
    const std::wstring name = fs::path(path).filename().wstring();
    if (std::ranges::any_of(kWatchedDlls, [&name](std::wstring_view dll) {
          return EqualsIgnoringCase(name, dll);
        })) {
      paths.push_back(path);
    }
  }
  std::ranges::sort(paths);
  return paths;
}

// The two DLLs' paths in the program's folder, sorted.
[[nodiscard]] std::vector<std::wstring> ShippedSymbolDlls() {
  std::vector<std::wstring> paths;
  paths.reserve(kSymbolDlls.size());
  for (const std::wstring_view name : kSymbolDlls) {
    paths.push_back((ProgramFolder() / name).wstring());
  }
  std::ranges::sort(paths);
  return paths;
}

[[nodiscard]] bool LocalMachineIsReal() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
    return false;
  }
  static_cast<void>(RegCloseKey(key));
  return true;
}

// The name of LocalMachineIsReal in this program, from its own PDB.
[[nodiscard]] Result<FoundSymbol> FindOwn(SymbolSession& session) {
  return ExecutablePath().and_then([&session](const std::wstring& program) {
    return SymbolImage::Open(program).and_then([&](const SymbolImage& image) {
      const auto rva =
          static_cast<std::uint32_t>(std::bit_cast<std::uintptr_t>(&LocalMachineIsReal) -
                                     std::bit_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
      return session.Find(image.handle(), program, rva, {});
    });
  });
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

TEST(SymbolSessionTest, RegistrationsFindsAProviderOfThisProcess) {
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

// Before the lookup below, which leaves msdia140.dll loaded. HKLM at every DLL load, the symbol
// DLLs' and any other, and after an Open that fails.
TEST(SymbolSessionTest, TheRedirectCoversNeitherTheLoadsNorAFailedOpen) {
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
    const auto session = SymbolSession::Open(ProgramFolder().wstring(), KitsFeedback::kOn);
    ASSERT_TRUE(session) << session.error().ToString();
  }
  EXPECT_EQ(redirected, std::vector<std::wstring>{}) << "loaded while HKLM was redirected";
  EXPECT_TRUE(std::ranges::contains(seen, kMsDiaFile));
  EXPECT_FALSE(std::ranges::contains(seen, std::wstring_view(L"symsrv.dll")));
  EXPECT_TRUE(LocalMachineIsReal());

  const test_support::ScopedTempDir empty;
  EXPECT_FALSE(SymbolSession::Open(empty.path().wstring(), KitsFeedback::kOn));
  EXPECT_TRUE(LocalMachineIsReal());
}

// The feedback setting hidden, whatever this machine's is: lookups work, and dbghelp.dll's feedback
// provider is not registered.
TEST(SymbolSessionTest, ASessionWithTheFeedbackSettingHiddenNamesAnAddress) {
  constexpr GUID kFeedback{.Data1 = 0xf2e3b31b,
                           .Data2 = 0x57b4,
                           .Data3 = 0x5003,
                           .Data4 = {0x40, 0x59, 0x47, 0x0d, 0x58, 0x64, 0x6d, 0xa4}};
  Result<SymbolSession> session = SymbolSession::Open(ProgramFolder().wstring(), KitsFeedback::kOn);
  ASSERT_TRUE(session) << session.error().ToString();
  EXPECT_TRUE(LocalMachineIsReal());
  const Result<FoundSymbol> found = FindOwn(*session);
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, SymbolSource::kPdb);
  EXPECT_TRUE(found->name.contains(L"LocalMachineIsReal")) << found->name;
  EXPECT_EQ(Registrations(kFeedback), 0U);
}

// The folders of the planted-DLL child, inside its program's folder.
constexpr std::wstring_view kCurrentFolder = L"current";
constexpr std::wstring_view kPathFolder = L"on_path";

// In a child whose program's folder PlantedDllsAreNotLoaded made: the loader rules hold for the
// process for good.
TEST(SymbolSessionTest, DISABLED_PlantedDllsChild) {
  const fs::path current = ProgramFolder() / kCurrentFolder;
  const std::array<std::wstring, 4> planted{L"srcsrv.dll", L"symaudit.dll",
                                            L"qi_planted_current.dll", L"qi_planted_path.dll"};
  ASSERT_NE(SetEnvironmentVariableW(L"PATH", (ProgramFolder() / kPathFolder).c_str()), 0);
  ASSERT_NE(SetEnvironmentVariableW(L"DBGHELP_DIA_PATH", current.c_str()), 0);
  ASSERT_NE(SetEnvironmentVariableW(L"dbghelp_mock", L"1"), 0);
  ASSERT_NE(SetEnvironmentVariableW(L"QI_DBGHELP_KEPT", L"1"), 0);
  fs::current_path(current);
  // The control: every place is searched until the rules apply.
  for (const std::wstring& name : planted) {
    EXPECT_TRUE(LoadedModule::Load(name, LoadAs::kModule)) << name;
  }
  const Result<void> applied = ApplyLoaderRules();
  ASSERT_TRUE(applied) << applied.error().ToString();
  EXPECT_FALSE(EnvironmentVariable(L"DBGHELP_DIA_PATH"));
  EXPECT_FALSE(EnvironmentVariable(L"dbghelp_mock"));
  EXPECT_TRUE(EnvironmentVariable(L"QI_DBGHELP_KEPT"));

  Result<SymbolSession> session =
      SymbolSession::Open(ProgramFolder().wstring(), QueryKitsFeedback());
  ASSERT_TRUE(session) << session.error().ToString();
  const Result<FoundSymbol> found = FindOwn(*session);
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, SymbolSource::kPdb);
  for (const std::wstring& name : planted) {
    const auto refused = LoadedModule::Load(name, LoadAs::kModule);
    ASSERT_FALSE(refused) << name;
    EXPECT_EQ(refused.error().code(), static_cast<std::uint32_t>(ERROR_MOD_NOT_FOUND)) << name;
  }
  // As dbghelp.dll loads them: by name.
  for (const std::wstring_view name : kSymbolDlls) {
    EXPECT_TRUE(LoadedModule::Load(std::wstring(name), LoadAs::kModule));
  }
  EXPECT_EQ(LoadedSymbolDlls(), ShippedSymbolDlls());
}

// The child is a copy of this program in a temporary folder with the plants in it, so a child ended
// at the bound leaves nothing in the build's folder.
TEST(SymbolSessionTest, PlantedDllsAreNotLoaded) {
  const test_support::ScopedTempDir folder;
  const fs::path program = ValueOf(ExecutablePath()).value_or(std::wstring());
  const fs::path copy = folder.path() / program.filename();
  fs::copy_file(program, copy);
  fs::copy_file(fs::path(program).replace_extension(L".pdb"),
                fs::path(copy).replace_extension(L".pdb"));
  for (const std::wstring_view name : kSymbolDlls) {
    fs::copy_file(ProgramFolder() / name, folder.path() / name);
  }
  const fs::path current = folder.path() / kCurrentFolder;
  const fs::path on_path = folder.path() / kPathFolder;
  fs::create_directory(current);
  fs::create_directory(on_path);
  const std::array<fs::path, 7> plants{folder.path() / L"srcsrv.dll",
                                       folder.path() / L"symaudit.dll",
                                       current / L"qi_planted_current.dll",
                                       on_path / L"qi_planted_path.dll",
                                       current / kDbgHelpFile,
                                       current / L"symsrv.dll",
                                       current / kMsDiaFile};
  for (const fs::path& plant : plants) {
    fs::copy_file(ProgramFolder() / L"qi_fixture_plain.dll", plant);
  }
  const Result<test_support::ChildOutcome> child = test_support::RunExecutable(
      copy.wstring(),
      test_support::DisabledTestArguments(L"SymbolSessionTest", L"PlantedDllsChild"), kBound);
  ASSERT_TRUE(child) << child.error().ToString();
  EXPECT_EQ(child->exit_code, 0U) << child->output;
}

// dbghelp.dll takes a reference on msdia140.dll at its first lookup and never releases it, so that
// one DLL stays loaded; a second session adds nothing.
TEST(SymbolSessionTest, HandlesReturnToTheirStart) {
  const auto use = [] {
    Result<SymbolSession> session =
        SymbolSession::Open(ProgramFolder().wstring(), QueryKitsFeedback());
    ASSERT_TRUE(session) << session.error().ToString();
    EXPECT_EQ(LoadedSymbolDlls(), ShippedSymbolDlls());
    EXPECT_TRUE(ValueOf(FindOwn(*session)));
  };
  // The first use leaves handles that system DLLs keep. With the Windows Kits feedback setting on,
  // the second can end with one fewer: a cached handle of HKEY_LOCAL_MACHINE, the key each Open
  // redirects and restores.
  constexpr int kWarmUps = 2;
  for (int i = 0; i < kWarmUps; ++i) {
    use();
  }
  const std::vector<std::wstring> loaded = LoadedSymbolDlls();
  const test_support::HandleCountGuard handles;
  constexpr int kUses = 4;
  for (int i = 0; i < kUses; ++i) {
    use();
    EXPECT_EQ(handles.Delta(), std::optional<std::int64_t>(0)) << "after counted use " << i + 1;
  }
  EXPECT_EQ(LoadedSymbolDlls(), loaded);
}

}  // namespace
}  // namespace qi::native
