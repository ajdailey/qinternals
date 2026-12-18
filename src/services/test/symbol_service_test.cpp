// Options > Symbols' service: the choices it refuses, the keys it saves, the diagnostics line that
// says whether a server is set without its URL, Test without a symbol engine, the PDB a stopped
// Test keeps held until its lookup ends, and the cache folder opened and cleared.

#include "qi/services/symbol_service.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "debug_builder.h"
#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/native/folders.h"
#include "qi/native/https_get.h"
#include "qi/native/symbols.h"
#include "qi/settings/settings.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/workers.h"
#include "rename_probe.h"
#include "shell_services_fixture.h"

namespace qi::services {
namespace {

using enrich::testing::IsRefused;
using enrich::testing::RenameAndBack;
using enrich::testing::RenamesWithin;

// Serves `body` for any URL.
class ServingTransport final : public enrich::SymbolTransport {
 public:
  explicit ServingTransport(std::vector<std::byte> body) : body_(std::move(body)) {}

  [[nodiscard]] Result<native::HttpsStatus> Get(const std::wstring& /*url*/,
                                                const std::stop_token& /*stop*/,
                                                const native::HttpsBodySink& sink) override {
    if (Result<void> taken = sink(body_); !taken) {
      return std::unexpected(taken.error());
    }
    return native::HttpsStatus::kOk;
  }

 private:
  std::vector<std::byte> body_;
};

// A downloader on Workers of its own whose transport serves `body`, shut down first.
class ServingDownloader {
 public:
  explicit ServingDownloader(std::vector<std::byte> body)
      : workers_({}, log_),
        downloader_(workers_, log_, std::make_unique<ServingTransport>(std::move(body)), {}) {}
  ServingDownloader(const ServingDownloader&) = delete;
  ServingDownloader& operator=(const ServingDownloader&) = delete;
  ServingDownloader(ServingDownloader&&) = delete;
  ServingDownloader& operator=(ServingDownloader&&) = delete;
  ~ServingDownloader() { workers_.Shutdown(workers::Trigger::kRunEnd); }

  [[nodiscard]] enrich::SymbolDownloader& get() { return downloader_; }

 private:
  test_support::RecordingLogSink log_;
  workers::Workers workers_;
  enrich::SymbolDownloader downloader_;
};

// A symbol engine whose lookup waits until the test ends it.
class WaitingEngine final : public enrich::SymbolEngine {
 public:
  [[nodiscard]] const native::SymbolEngineInfo& info() const noexcept override { return info_; }
  void Find(enrich::SymbolQuery query, enrich::SymbolDone done) override {
    {
      const std::scoped_lock lock(mutex_);
      folder_ = std::move(query.pdb_folder);
      done_ = std::move(done);
    }
    asked_.release();
  }

  [[nodiscard]] bool WaitAsked() { return asked_.try_acquire_for(kBound); }
  [[nodiscard]] std::wstring folder() {
    const std::scoped_lock lock(mutex_);
    return folder_;
  }
  // Calls the waiting lookup's `done` and destroys it.
  void End() {
    enrich::SymbolDone done;
    {
      const std::scoped_lock lock(mutex_);
      done = std::exchange(done_, nullptr);
    }
    done(std::unexpected(Error::Win32(kErrorCancelled, L"mock lookup ended")));
  }

 private:
  native::SymbolEngineInfo info_{};
  std::mutex mutex_;
  std::wstring folder_;
  enrich::SymbolDone done_;
  std::binary_semaphore asked_{0};
};

struct ChoiceCase {
  SymbolChoice choice;
  SymbolChoiceProblem problem = SymbolChoiceProblem::kNotHttps;
};

TEST(SymbolServiceTest, CheckSymbolChoiceNamesEachProblem) {
  const std::wstring cache = L"C:\\Symbols";
  EXPECT_EQ(CheckSymbolChoice({.server = L"", .cache = cache}), std::nullopt);
  EXPECT_EQ(CheckSymbolChoice({.server = std::wstring(kMicrosoftSymbolServer), .cache = cache}),
            std::nullopt);
  const std::array kCases{
      ChoiceCase{.choice = {.server = L"http://mock-host", .cache = cache},
                 .problem = SymbolChoiceProblem::kNotHttps},
      ChoiceCase{.choice = {.server = L"https://", .cache = cache},
                 .problem = SymbolChoiceProblem::kNoHost},
      ChoiceCase{.choice = {.server = L"https://user:pass@mock-host", .cache = cache},
                 .problem = SymbolChoiceProblem::kCredentials},
      ChoiceCase{.choice = {.server = L"https://mock-host/?a", .cache = cache},
                 .problem = SymbolChoiceProblem::kQuery},
      ChoiceCase{.choice = {.server = L"https://mock-host/#a", .cache = cache},
                 .problem = SymbolChoiceProblem::kFragment},
      ChoiceCase{.choice = {.server = L"https://mock host", .cache = cache},
                 .problem = SymbolChoiceProblem::kUrlCharacter},
      ChoiceCase{.choice = {.server = L"", .cache = L"Symbols"},
                 .problem = SymbolChoiceProblem::kCacheNotLocal},
      ChoiceCase{.choice = {.server = L"", .cache = L"C:\\a;b"},
                 .problem = SymbolChoiceProblem::kCacheCharacter},
  };
  for (const ChoiceCase& entry : kCases) {
    EXPECT_EQ(CheckSymbolChoice(entry.choice), std::optional(entry.problem))
        << entry.choice.server << L" " << entry.choice.cache;
  }
}

TEST(SymbolServiceTest, AValueTheDialogWouldRefuseReadsAsItsDefault) {
  const settings::PortableLocation location(L"C:\\mock");
  EXPECT_EQ(SymbolChoiceOf(settings::Settings(), &location),
            (SymbolChoice{.server = L"", .cache = L"C:\\mock\\Symbols"}));
  const settings::Settings edited = settings::Settings()
                                        .WithValue(settings::kSymbolServerKey, L"http://mock-host")
                                        .WithValue(settings::kSymbolCacheKey, L"relative");
  EXPECT_EQ(SymbolChoiceOf(edited, &location),
            (SymbolChoice{.server = L"", .cache = L"C:\\mock\\Symbols"}));
  EXPECT_EQ(DefaultSymbolCache(nullptr), L"");
}

TEST(SymbolServiceTest, ApplySavesTheServerAndNoKeyForTheDefaultCache) {
  Harness harness;
  SymbolService& symbols = *harness.services().symbols;
  const std::wstring fallback = symbols.default_cache();
  EXPECT_EQ(fallback, (harness.folder() / L"Symbols").wstring());
  EXPECT_EQ(symbols.choice(), (SymbolChoice{.server = L"", .cache = fallback}));
  const SymbolChoice chosen{.server = L"https://mock-host/symbols", .cache = fallback};
  symbols.Apply(chosen);
  EXPECT_EQ(symbols.choice(), chosen);
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) {
    return s.Value(settings::kSymbolServerKey) == L"https://mock-host/symbols" &&
           !s.Value(settings::kSymbolCacheKey);
  }));
  symbols.Apply({.server = L"", .cache = L"C:\\Mock Symbols"});
  EXPECT_TRUE(harness.SettingsReach([](const settings::Settings& s) {
    return !s.Value(settings::kSymbolServerKey) &&
           s.Value(settings::kSymbolCacheKey) == L"C:\\Mock Symbols";
  }));
  symbols.Apply({.server = L"http://refused", .cache = fallback});
  EXPECT_EQ(symbols.choice().server, L"") << "a refused choice changes nothing";
}

// The bytes of the diagnostics zip `harness` saves now (stored, not compressed).
[[nodiscard]] std::string SavedBundle(Harness& harness) {
  Received<std::wstring> saved;
  static_cast<void>(
      harness.services().log->SaveDiagnostics(kGeneration, harness.Guard(), harness.Record(saved)));
  harness.DrainUntil(saved);
  if (!saved.result || !*saved.result) {
    ADD_FAILURE() << "no bundle";
    return {};
  }
  std::ifstream file(std::filesystem::path(**saved.result), std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>{}};
}

// The save of the choice is waited for first, so the bundle copies a file that holds the URL.
TEST(SymbolServiceTest, DiagnosticsSayWhetherAServerIsSetNotItsUrl) {
  Harness harness;
  harness.services().symbols->Apply(
      {.server = L"https://mock-secret-host/symbols", .cache = L"C:\\Mock Symbols"});
  ASSERT_TRUE(harness.SettingsReach([](const settings::Settings& s) {
    return s.Value(settings::kSymbolServerKey) == L"https://mock-secret-host/symbols";
  }));
  const std::string bytes = SavedBundle(harness);
  EXPECT_NE(bytes.find("Symbol server: set; cache: C:\\Mock Symbols"), std::string::npos);
  EXPECT_NE(bytes.find("symbols.server=<set>"), std::string::npos);
  EXPECT_NE(bytes.find("symbols.cache=C:\\Mock Symbols"), std::string::npos);
  EXPECT_EQ(bytes.find("mock-secret-host"), std::string::npos);
}

// A withheld key with an empty value is left out; the other lines stay as written.
TEST(SymbolServiceTest, AnEmptyWithheldValueIsLeftOut) {
  Harness harness;
  std::ofstream(harness.folder() / L"qinternals.conf", std::ios::binary)
      << "version=1\r\nsymbols.server=\r\nview.theme=dark\r\n";
  const std::string bytes = SavedBundle(harness);
  EXPECT_EQ(bytes.find("symbols.server"), std::string::npos);
  EXPECT_NE(bytes.find("version=1\r\nview.theme=dark\r\n"), std::string::npos);
}

// A BOM before the first key, which the settings reader skips, does not hide the key.
TEST(SymbolServiceTest, AWithheldKeyAfterABomIsWithheld) {
  Harness harness;
  std::ofstream(harness.folder() / L"qinternals.conf", std::ios::binary)
      << "\xEF\xBB\xBFsymbols.server=https://mock-secret-host/x\r\nversion=1\r\n";
  const std::string bytes = SavedBundle(harness);
  EXPECT_NE(bytes.find("\xEF\xBB\xBFsymbols.server=<set>\r\n"), std::string::npos);
  EXPECT_EQ(bytes.find("mock-secret-host"), std::string::npos);
}

TEST(SymbolServiceTest, TestWithoutASymbolEngineFails) {
  Harness harness;
  Received<SymbolTestResult> tested;
  static_cast<void>(harness.services().symbols->Test(
      {.server = L"", .cache = harness.services().symbols->default_cache()}, kGeneration,
      harness.Guard(), harness.Record(tested)));
  harness.DrainUntil(tested);
  EXPECT_EQ(ErrorCode(tested.result), static_cast<std::uint32_t>(ERROR_NOT_SUPPORTED));
  EXPECT_EQ(tested.busy_at_completion, 0U);
}

TEST(SymbolServiceTest, OpenCacheCreatesItOwnerOnlyAndClearCacheEmptiesTheLayout) {
  Harness harness;
  const std::filesystem::path cache = harness.folder() / L"Symbols";
  Received<void> opened;
  static_cast<void>(harness.services().symbols->OpenCache(cache.wstring(), kGeneration,
                                                          harness.Guard(), harness.Record(opened)));
  harness.DrainUntil(opened);
  ASSERT_TRUE(opened.result && *opened.result);
  EXPECT_EQ(harness.launcher().opened(), std::vector<std::wstring>{cache.wstring()});
  EXPECT_EQ(native::HasOwnerOnlyAcl(cache.wstring()), Result<bool>(true));

  const std::filesystem::path key = cache / L"mock.pdb" / L"76543210BA98FEDC0123456789ABCDEF3";
  std::filesystem::create_directories(key);
  std::ofstream(key / L"mock.pdb") << "mock";
  Received<SymbolCacheCleared> cleared;
  static_cast<void>(harness.services().symbols->ClearCache(
      cache.wstring(), kGeneration, harness.Guard(), harness.Record(cleared)));
  harness.DrainUntil(cleared);
  ASSERT_TRUE(cleared.result && *cleared.result);
  EXPECT_EQ(**cleared.result, (SymbolCacheCleared{.removed = 1, .kept = 0}));
  EXPECT_FALSE(std::filesystem::exists(cache / L"mock.pdb"));
}

// A Test stopped while its lookup waits: the PDB stays held until the lookup ends.
TEST(SymbolServiceTest, AStoppedTestKeepsThePdbHeldUntilItsLookupEnds) {
  const Result<native::ImageAddress> ntclose = native::ExportAddress(L"ntdll.dll", "NtClose");
  ASSERT_TRUE(ntclose) << ntclose.error().ToString();
  const Result<enrich::PdbKey> pdb = enrich::ReadPdbKey(ntclose->image);
  ASSERT_TRUE(pdb) << pdb.error().ToString();
  ServingDownloader downloads(pe::testing::BuildPdb({.guid = pdb->reference.guid,
                                                     .info_age = pdb->reference.age,
                                                     .dbi_age = pdb->reference.age}));
  WaitingEngine engine;
  Harness harness(true, &downloads.get(), &engine);
  SymbolService& symbols = *harness.services().symbols;
  Received<SymbolTestResult> tested;
  Ticket ticket =
      symbols.Test({.server = L"https://mock-host/symbols", .cache = symbols.default_cache()},
                   kGeneration, harness.Guard(), harness.Record(tested));
  ASSERT_TRUE(engine.WaitAsked());
  const std::filesystem::path file = std::filesystem::path(engine.folder()) / pdb->name;
  EXPECT_TRUE(IsRefused(RenameAndBack(file))) << "held while the lookup waits";
  ticket.Cancel();
  harness.DrainUntil(tested);
  EXPECT_EQ(ErrorCode(tested.result), kErrorCancelled);
  EXPECT_TRUE(IsRefused(RenameAndBack(file))) << "held after Test returned";
  engine.End();
  EXPECT_TRUE(RenamesWithin(file, kBound));
}

}  // namespace
}  // namespace qi::services
