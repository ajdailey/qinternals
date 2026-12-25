// The symbol engine over the DLLs beside this test: which copies load, what is planted in the
// program's and the current folder and on PATH, a missing and a changed DLL, a symbol of this
// test's own PDB, the images it refuses, and what is left after the engine is destroyed.

#include "qi/enrich/symbol_engine.h"

#include <gtest/gtest.h>
#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/native/loader_rules.h"
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/native/testing/module_fixtures.h"
#include "qi/native/text.h"
#include "qi/test_support/child_process.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

using native::testing::LoadAs;
using native::testing::LoadedModule;

// The names LoadedSymbolDlls looks for: a session's DLLs and symsrv.dll, which none may load.
constexpr std::array<std::wstring_view, 3> kWatchedDlls{native::kDbgHelpFile, native::kMsDiaFile,
                                                        L"symsrv.dll"};

// The paths of the modules loaded in this process under a symbol DLL's name, sorted. A test
// compares with the list at its start: the AddressSanitizer runtime loads dbghelp.dll, and
// msdia140.dll stays loaded after an earlier test's lookup.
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
          return native::EqualsIgnoringCase(name, dll);
        })) {
      paths.push_back(path);
    }
  }
  std::ranges::sort(paths);
  return paths;
}

// Those three paths in the program's folder, sorted.
[[nodiscard]] std::vector<std::wstring> ShippedSymbolDlls() {
  std::vector<std::wstring> paths;
  paths.reserve(kSymbolDlls.size());
  for (const std::wstring_view name : kSymbolDlls) {
    paths.push_back((ProgramFolder() / name).wstring());
  }
  std::ranges::sort(paths);
  return paths;
}

TEST(SymbolEngineTest, TheDllsLoadFromTheProgramFolder) {
  Harness harness(ProgramFolder().wstring());
  const native::SymbolEngineInfo& info = harness.engine().info();
  ASSERT_FALSE(info.unavailable) << ReasonOf(info).ToString();
  EXPECT_TRUE(native::EqualsIgnoringCase(info.folder, ProgramFolder().wstring())) << info.folder;
  EXPECT_TRUE(info.dbghelp_version.starts_with(L"10.0.")) << info.dbghelp_version;
  EXPECT_TRUE(info.msdia_version.starts_with(L"14.")) << info.msdia_version;
  EXPECT_EQ(harness.log().Count(L"INFO dbghelp.dll " + info.dbghelp_version), 1U);
  EXPECT_TRUE(ValueOf(harness.Find(TargetQuery())));
  EXPECT_EQ(LoadedSymbolDlls(), ShippedSymbolDlls()) << "one copy of each after a lookup";
}

// The program's folder holds no symsrv.dll: the session opens, the lookup reads the PDB, and
// symsrv.dll is not loaded from anywhere.
TEST(SymbolEngineTest, ASessionAndALookupNeedNoSymSrv) {
  ASSERT_FALSE(fs::exists(ProgramFolder() / L"symsrv.dll"))
      << "left by an earlier build: delete it";
  Harness harness(ProgramFolder().wstring());
  ASSERT_FALSE(harness.engine().info().unavailable) << ReasonOf(harness.engine().info()).ToString();
  const auto found = harness.Find(TargetQuery());
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, native::SymbolSource::kPdb);
  EXPECT_EQ(found->name, kTargetName);
  EXPECT_FALSE(std::ranges::any_of(LoadedSymbolDlls(), [](const std::wstring& path) {
    return native::EqualsIgnoringCase(fs::path(path).filename().wstring(), L"symsrv.dll");
  }));
}

// Each DLL in turn is the one missing: the folder holds the other.
TEST(SymbolEngineTest, AMissingDllMakesItUnavailable) {
  const std::vector<std::wstring> at_start = LoadedSymbolDlls();
  for (const std::wstring_view missing : kSymbolDlls) {
    const test_support::ScopedTempDir folder;
    for (const std::wstring_view name : kSymbolDlls) {
      if (name != missing) {
        fs::copy_file(ProgramFolder() / name, folder.path() / name);
      }
    }
    Harness harness(folder.path().wstring());
    const native::SymbolEngineInfo& info = harness.engine().info();
    ASSERT_TRUE(info.unavailable) << missing.data();
    const Error reason = ReasonOf(info);
    EXPECT_EQ(reason.code(), static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
    EXPECT_TRUE(reason.operation().contains(missing)) << reason.operation();
    EXPECT_TRUE(info.folder.empty());
    EXPECT_EQ(harness.log().Count(L"WARN symbols unavailable: "), 1U);
    const auto answer = harness.Find(TargetQuery());
    ASSERT_FALSE(answer);
    EXPECT_EQ(answer.error(), reason);
    EXPECT_EQ(LoadedSymbolDlls(), at_start) << "no copy from elsewhere";
  }
}

TEST(SymbolEngineTest, AChangedDllMakesItUnavailable) {
  const std::vector<std::wstring> at_start = LoadedSymbolDlls();
  for (const std::wstring_view changed : kSymbolDlls) {
    const test_support::ScopedTempDir folder;
    for (const std::wstring_view name : kSymbolDlls) {
      fs::copy_file(ProgramFolder() / name, folder.path() / name);
    }
    // Data after the image: the loader accepts the file.
    std::ofstream(folder.path() / changed, std::ios::binary | std::ios::app) << "mock";
    Harness harness(folder.path().wstring());
    const native::SymbolEngineInfo& info = harness.engine().info();
    ASSERT_TRUE(info.unavailable) << changed.data();
    const Error reason = ReasonOf(info);
    EXPECT_EQ(reason.code(), static_cast<std::uint32_t>(ERROR_INVALID_IMAGE_HASH));
    EXPECT_TRUE(reason.operation().contains(changed)) << reason.operation();
    EXPECT_TRUE(reason.operation().contains(L"SHA-256")) << reason.operation();
    EXPECT_EQ(LoadedSymbolDlls(), at_start);
  }
}

// The folders of the planted-DLL child, inside its program's folder.
constexpr std::wstring_view kCurrentFolder = L"current";
constexpr std::wstring_view kPathFolder = L"on_path";

// In a child whose program's folder PlantedDllsAreNotLoaded made: the loader rules hold for the
// process for good.
TEST(SymbolEngineTest, DISABLED_PlantedDllsChild) {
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
  const Result<void> applied = native::ApplyLoaderRules();
  ASSERT_TRUE(applied) << applied.error().ToString();
  EXPECT_FALSE(native::EnvironmentVariable(L"DBGHELP_DIA_PATH"));
  EXPECT_FALSE(native::EnvironmentVariable(L"dbghelp_mock"));
  EXPECT_TRUE(native::EnvironmentVariable(L"QI_DBGHELP_KEPT"));

  Harness harness(ProgramFolder().wstring());
  ASSERT_FALSE(harness.engine().info().unavailable) << ReasonOf(harness.engine().info()).ToString();
  const auto found = harness.Find(TargetQuery());
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, native::SymbolSource::kPdb);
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
TEST(SymbolEngineTest, PlantedDllsAreNotLoaded) {
  const test_support::ScopedTempDir folder;
  const fs::path program = ValueOf(native::ExecutablePath()).value_or(std::wstring());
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
  const std::array<fs::path, 7> plants{
      folder.path() / L"srcsrv.dll",       folder.path() / L"symaudit.dll",
      current / L"qi_planted_current.dll", on_path / L"qi_planted_path.dll",
      current / native::kDbgHelpFile,      current / L"symsrv.dll",
      current / native::kMsDiaFile};
  for (const fs::path& plant : plants) {
    fs::copy_file(ProgramFolder() / L"qi_fixture_plain.dll", plant);
  }
  const Result<test_support::ChildOutcome> child = test_support::RunExecutable(
      copy.wstring(), test_support::DisabledTestArguments(L"SymbolEngineTest", L"PlantedDllsChild"),
      kBound);
  ASSERT_TRUE(child) << child.error().ToString();
  EXPECT_EQ(child->exit_code, 0U) << child->output;
}

TEST(SymbolEngineTest, NamesAnAddressFromThisProgramsPdb) {
  Harness harness(ProgramFolder().wstring());
  EXPECT_NE(symbol_target::NamedFunction(1), 0);
  const auto answer = harness.Find(TargetQuery());
  ASSERT_TRUE(answer) << answer.error().ToString();
  const native::FoundSymbol& found = *answer;
  EXPECT_EQ(found.source, native::SymbolSource::kPdb) << found.name;
  EXPECT_EQ(found.name, kTargetName);
  EXPECT_EQ(found.offset, kIntoFunction);
  EXPECT_TRUE(native::EqualsIgnoringCase(
      fs::path(found.pdb).filename().wstring(),
      fs::path(TargetQuery().image).replace_extension(L".pdb").filename().wstring()))
      << found.pdb;
}

// Refused before DbgHelp opens anything.
TEST(SymbolEngineTest, RefusesAnImageOnAShareOrInAFolderWithASemicolon) {
  Harness harness(ProgramFolder().wstring());
  const auto shared = harness.Find({.image = L"\\\\qi-mock-host\\share\\mock.exe"});
  ASSERT_FALSE(shared);
  EXPECT_EQ(shared.error().code(), static_cast<std::uint32_t>(ERROR_NOT_SUPPORTED));
  const auto split = harness.Find({.image = L"C:\\mock;folder\\mock.exe"});
  ASSERT_FALSE(split);
  EXPECT_EQ(split.error().code(), static_cast<std::uint32_t>(ERROR_BAD_PATHNAME));
}

// An address outside every symbol: the error says what DbgHelp had loaded.
TEST(SymbolEngineTest, AFailedLookupNamesTheSymbolsLoaded) {
  Harness harness(ProgramFolder().wstring());
  constexpr std::uint32_t kPastTheImage = 0x7FFF0000;
  const auto answer = harness.Find({.image = TargetQuery().image, .rva = kPastTheImage});
  ASSERT_FALSE(answer);
  EXPECT_TRUE(answer.error().operation().contains(L"symbol type ")) << answer.error().ToString();
  EXPECT_TRUE(answer.error().operation().contains(L"qi_enrich_test.pdb"))
      << answer.error().ToString();
}

// An image that is not there fails its own request only.
TEST(SymbolEngineTest, AnswersEveryRequestOfSeveralCallers) {
  constexpr int kCallers = 4;
  constexpr int kRounds = 4;
  Harness harness(ProgramFolder().wstring());
  const SymbolQuery missing{.image = (ProgramFolder() / L"qi_no_such_image.exe").wstring()};
  std::counting_semaphore<kCallers> finished{0};
  for (int i = 0; i < kCallers; ++i) {
    static_cast<void>(harness.workers().Submit(
        workers::Pool::kCpu, L"caller", [&](const std::stop_token& /*stop*/) {
          for (int round = 0; round < kRounds; ++round) {
            EXPECT_FALSE(harness.Find(missing));
            const auto found = harness.Find(TargetQuery());
            EXPECT_TRUE(found) << (found ? L"" : found.error().ToString());
          }
          finished.release();
        }));
  }
  for (int i = 0; i < kCallers; ++i) {
    ASSERT_TRUE(finished.try_acquire_for(kBound));
  }
}

// Caller B asks while the thread start for caller A's request is failing.
TEST(SymbolEngineTest, AFailedThreadStartLeavesTheOtherRequestsGoingOn) {
  std::atomic<bool> armed{true};
  std::function<void()> ask_b;
  Harness harness(ProgramFolder().wstring(), {.before_thread_start = [&armed, &ask_b] {
                    if (armed.exchange(false)) {
                      ask_b();
                      throw std::runtime_error("planted thread failure");
                    }
                  }});
  std::atomic<int> answers_a{0};
  std::binary_semaphore answered_b{0};
  ask_b = [&harness, &answered_b] {
    harness.engine().Find(TargetQuery(), [&answered_b](const Result<native::FoundSymbol>& result) {
      EXPECT_TRUE(result) << (result ? L"" : result.error().ToString());
      answered_b.release();
    });
  };
  EXPECT_THROW(harness.engine().Find(
                   TargetQuery(),
                   [&answers_a](const Result<native::FoundSymbol>& /*result*/) { ++answers_a; }),
               std::runtime_error);
  EXPECT_TRUE(answered_b.try_acquire_for(kBound));
  EXPECT_TRUE(ValueOf(harness.Find(TargetQuery()))) << "the engine goes on";
  harness.workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(answers_a.load(), 0) << "A saw the failure";
}

// No thread starts at all: B is answered with the failure before A's Find throws.
TEST(SymbolEngineTest, WithNoThreadEveryWaitingRequestGetsTheFailure) {
  std::atomic<bool> armed{true};
  std::atomic<int> failures_b{0};
  std::function<void()> ask_b;
  Harness harness(ProgramFolder().wstring(), {.before_thread_start = [&armed, &ask_b] {
                    if (armed.exchange(false)) {
                      ask_b();
                    }
                    throw std::runtime_error("planted thread failure");
                  }});
  ask_b = [&harness, &failures_b] {
    harness.engine().Find(TargetQuery(), [&failures_b](const Result<native::FoundSymbol>& result) {
      EXPECT_FALSE(result);
      ++failures_b;
    });
  };
  EXPECT_THROW(harness.engine().Find(TargetQuery(), [](const auto& /*result*/) {}),
               std::runtime_error);
  EXPECT_EQ(failures_b.load(), 1);
}

[[nodiscard]] std::size_t ModuleCount() {
  DWORD bytes = 0;
  HMODULE first = nullptr;
  EXPECT_NE(K32EnumProcessModules(GetCurrentProcess(), &first, sizeof(HMODULE), &bytes), 0);
  return bytes / sizeof(HMODULE);
}

// dbghelp.dll takes a reference on msdia140.dll at its first lookup and never releases it, so that
// one DLL stays loaded; a second engine adds nothing.
TEST(SymbolEngineTest, HandlesAndModulesReturnToTheirStart) {
  const std::vector<std::wstring> at_start = LoadedSymbolDlls();
  {
    Harness harness(ProgramFolder().wstring());
    EXPECT_EQ(LoadedSymbolDlls(), ShippedSymbolDlls());
  }
  EXPECT_EQ(LoadedSymbolDlls(), at_start) << "an engine without a lookup";
  const auto use = [] {
    Harness harness(ProgramFolder().wstring());
    EXPECT_TRUE(ValueOf(harness.Find(TargetQuery())));
  };
  use();  // System DLLs keep handles from their first use.
  const std::size_t modules = ModuleCount();
  // A handle of the first use that a system thread closes only after the guard has counted it takes
  // the count below its start, and is no leak. Over several uses, one leaked by each still shows
  // beside it, as does one of others closed by each.
  constexpr int kUses = 8;
  const test_support::HandleCountGuard handles;
  for (int i = 0; i < kUses; ++i) {
    use();
  }
  const std::optional<std::int64_t> delta = handles.Delta();
  ASSERT_TRUE(delta.has_value());
  EXPECT_LE(*delta, 0) << "handles left open";
  EXPECT_GT(*delta, -kUses) << "handles of others closed";
  EXPECT_EQ(ModuleCount(), modules);
  std::vector<std::wstring> expected = at_start;
  const std::wstring msdia = (ProgramFolder() / native::kMsDiaFile).wstring();
  if (!std::ranges::contains(expected, msdia)) {
    expected.push_back(msdia);
    std::ranges::sort(expected);
  }
  EXPECT_EQ(LoadedSymbolDlls(), expected);
}

}  // namespace
}  // namespace qi::enrich
