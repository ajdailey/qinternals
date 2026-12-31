// The symbol engine over the DLLs beside this test, its lookups in a helper that is this program
// again: no symbol DLL in this process, a missing and a changed DLL, a symbol of this test's own
// PDB, the images it refuses, and what is left after the engine is destroyed.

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
#include "qi/native/symbols.h"
#include "qi/native/system_info.h"
#include "qi/native/text.h"
#include "qi/test_support/handle_count_guard.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/result_value.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

// The names LoadedSymbolDlls looks for.
constexpr std::array<std::wstring_view, 3> kWatchedDlls{native::kDbgHelpFile, native::kMsDiaFile,
                                                        L"symsrv.dll"};

// The paths of the modules loaded in this process under a symbol DLL's name, sorted. A test
// compares with the list at its start: the AddressSanitizer runtime loads dbghelp.dll.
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

TEST(SymbolEngineTest, TheDllsAreTheProgramFoldersAndDoNotLoadHere) {
  const std::vector<std::wstring> at_start = LoadedSymbolDlls();
  Harness harness(ProgramFolder().wstring());
  const native::SymbolEngineInfo& info = harness.engine().info();
  ASSERT_FALSE(info.unavailable) << ReasonOf(info).ToString();
  EXPECT_TRUE(native::EqualsIgnoringCase(info.folder, ProgramFolder().wstring())) << info.folder;
  EXPECT_TRUE(info.dbghelp_version.starts_with(L"10.0.")) << info.dbghelp_version;
  EXPECT_TRUE(info.msdia_version.starts_with(L"14.")) << info.msdia_version;
  EXPECT_EQ(harness.log().Count(L"INFO dbghelp.dll " + info.dbghelp_version), 1U);
  EXPECT_TRUE(ValueOf(harness.Find(TargetQuery())));
  EXPECT_EQ(LoadedSymbolDlls(), at_start) << "loaded outside the helper";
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

// Refused before a helper gets the image.
TEST(SymbolEngineTest, RefusesAnImageOnAShareOrInAFolderWithASemicolon) {
  Harness harness(ProgramFolder().wstring());
  const auto shared = harness.Find({.image = L"\\\\qi-mock-host\\share\\mock.exe"});
  ASSERT_FALSE(shared);
  EXPECT_EQ(shared.error().code(), static_cast<std::uint32_t>(ERROR_NOT_SUPPORTED));
  const test_support::ScopedTempDir dir;
  const fs::path folder = dir.path() / L"mock;folder";
  fs::create_directory(folder);
  fs::copy_file(ProgramFolder() / L"qi_fixture_plain.dll", folder / L"mock.dll");
  const auto split = harness.Find({.image = (folder / L"mock.dll").wstring()});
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

// The helper goes with the engine's Workers.
TEST(SymbolEngineTest, HandlesReturnToTheirStart) {
  const auto use = [] {
    Harness harness(ProgramFolder().wstring());
    EXPECT_TRUE(ValueOf(harness.Find(TargetQuery())));
  };
  use();  // The first leaves handles that system DLLs keep.
  const test_support::HandleCountGuard handles;
  constexpr int kUses = 4;
  for (int i = 0; i < kUses; ++i) {
    use();
    EXPECT_EQ(handles.Delta(), std::optional<std::int64_t>(0)) << "after counted use " << i + 1;
  }
}

}  // namespace
}  // namespace qi::enrich
