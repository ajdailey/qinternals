// The symbol downloader through WinHTTP to a loopback listener that never answers, which stands
// for a silent server; leftovers and Clear Cache; and the symbol engine with a downloader, which
// fetches a PDB missing beside its image and then reads it from the cache.

#include <gtest/gtest.h>

// clang-format off
// winsock2.h after windows.h is valid under WIN32_LEAN_AND_MEAN, which the build defines; wil's
// socket owner needs winsock2.h first.
#include <windows.h>
#include <winsock2.h>
#include <wil/resource.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <stdexcept>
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
#include "qi/native/kits_feedback.h"
#include "qi/native/run_user.h"
#include "qi/native/symbols.h"
#include "qi/test_support/fake_run_user.h"
#include "qi/test_support/folder_dacl.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "symbol_download_fakes.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

// A loopback listener that accepts connections and never answers: the system completes each
// connection, and nothing is ever sent back.
class SilentServer {
 public:
  SilentServer() : started_(Start()), socket_(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // sockaddr and sockaddr_in are both 16 bytes; the calls take the generic one.
    sockaddr generic{};
    static_assert(sizeof(generic) == sizeof(address));
    std::memcpy(&generic, &address, sizeof(address));
    int size = sizeof(generic);
    if (!socket_.is_valid() || bind(socket_.get(), &generic, size) != 0 ||
        listen(socket_.get(), SOMAXCONN) != 0 || getsockname(socket_.get(), &generic, &size) != 0) {
      return;
    }
    std::memcpy(&address, &generic, sizeof(address));
    port_ = ntohs(address.sin_port);
  }
  SilentServer(const SilentServer&) = delete;
  SilentServer& operator=(const SilentServer&) = delete;
  SilentServer(SilentServer&&) = delete;
  SilentServer& operator=(SilentServer&&) = delete;
  ~SilentServer() {
    socket_.reset();
    if (started_) {
      static_cast<void>(WSACleanup());
    }
  }

  [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
  [[nodiscard]] std::wstring url() const { return std::format(L"https://127.0.0.1:{}/s", port_); }

 private:
  [[nodiscard]] static bool Start() {
    constexpr WORD kVersion = MAKEWORD(2, 2);
    WSADATA data{};
    return WSAStartup(kVersion, &data) == 0;
  }

  bool started_;
  wil::unique_socket socket_;
  std::uint16_t port_ = 0;
};

// Through WinHTTP: Cancel ends the wait for a server that never answers, 30 s before the receive
// limit would.
TEST(SymbolDownloaderTest, CancelEndsTheWaitForASilentServer) {
  const SilentServer silent;
  ASSERT_NE(silent.port(), 0);
  Downloads downloads(MakeHttpsTransport());
  Answer answer;
  const std::uint64_t id =
      downloads.downloader().Fetch(MockKey(), downloads.config(silent.url()), answer.Done());
  // The request reaches the listener's backlog and waits there.
  EXPECT_FALSE(answer.Wait(std::chrono::milliseconds{1000}));
  downloads.downloader().Cancel(id);
  ASSERT_TRUE(answer.Wait(kQuick));
  EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  // Cancel answers at once whatever the transport does; the proof that the wait ended is that the
  // next transfer starts, which it does only once the canceled one has ended.
  Answer next;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(L""), next.Done()));
  ASSERT_TRUE(next.Wait(kQuick)) << "the canceled transfer still holds the downloader";
}

TEST(SymbolDownloaderTest, TheShutdownEndsTheWaitForASilentServer) {
  const SilentServer silent;
  ASSERT_NE(silent.port(), 0);
  Downloads downloads(MakeHttpsTransport());
  Answer answer;
  static_cast<void>(
      downloads.downloader().Fetch(MockKey(), downloads.config(silent.url()), answer.Done()));
  EXPECT_FALSE(answer.Wait(std::chrono::milliseconds{1000}));
  const auto start = Clock::now();
  downloads.workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_LT(Clock::now() - start, workers::kDefaultJoinBound);
  ASSERT_TRUE(answer.Wait(kQuick));
  EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  EXPECT_EQ(downloads.log().Count(L"WARN "), 0U);
}

TEST(SymbolDownloaderTest, AnHttpServerIsNeverAsked) {
  const Result<native::HttpsStatus> status = native::HttpsGet(
      {.url = L"http://127.0.0.1:9/s", .user_agent = L"QInternals/0", .limits = {}}, {},
      [](std::span<const std::byte> /*part*/) -> Result<void> { return {}; });
  ASSERT_FALSE(status);
  EXPECT_EQ(status.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_PARAMETER));
}

TEST(SymbolDownloaderTest, OldPartialFilesAreLeftoversAndClearCacheKeepsOtherFiles) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer answer;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done()));
  ASSERT_TRUE(answer.Wait());
  ASSERT_TRUE(answer.result);
  const fs::path cache = downloads.cache();
  const fs::path old_partial = cache / L"qi-download-4-0.partial";
  const fs::path new_partial = cache / L"qi-download-4-1.partial";
  const fs::path foreign = cache / L"report.partial";  // Not a name QInternals writes.
  const fs::path other = cache / L"mock.pdb" / L"readme.txt";
  for (const fs::path& file : {old_partial, new_partial, foreign, other}) {
    std::ofstream(file) << "mock";
  }
  const auto old = fs::file_time_type::clock::now() - std::chrono::hours{1};
  fs::last_write_time(old_partial, old);
  fs::last_write_time(foreign, old);
  answer.result->hold.reset();  // Clear Cache below deletes the file it holds.
  downloads.downloader().RemoveLeftovers(downloads.config());
  EXPECT_FALSE(fs::exists(old_partial));
  EXPECT_TRUE(fs::exists(new_partial)) << "another program's download in progress";
  EXPECT_TRUE(fs::exists(foreign));
  EXPECT_EQ(downloads.log().Count(L"INFO 1 partial downloads deleted"), 1U);

  const Result<CacheCleared> cleared = ClearSymbolCache(cache.wstring(), false, {});
  ASSERT_TRUE(cleared) << cleared.error().ToString();
  EXPECT_EQ(cleared->removed, 1U);
  EXPECT_EQ(cleared->kept, 0U);
  EXPECT_FALSE(downloads.downloader().Cached(MockKey()));
  EXPECT_FALSE(fs::exists(cache / L"mock.pdb" / MockKey().key)) << "left empty";
  std::vector<fs::path> left = downloads.Files();
  std::ranges::sort(left);
  EXPECT_EQ(left, (std::vector<fs::path>{L"mock.pdb\\readme.txt", L"qi-download-4-1.partial",
                                         L"report.partial"}));
}

// A key folder another program has open stays with the name folder above it; the next clear removes
// both.
TEST(SymbolDownloaderTest, ClearCacheLeavesAFolderInUse) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer answer;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done()));
  ASSERT_TRUE(answer.Wait());
  ASSERT_TRUE(answer.result) << answer.result.error().ToString();
  answer.result->hold.reset();
  const std::wstring cache = downloads.cache().wstring();
  const fs::path name = downloads.cache() / L"mock.pdb";
  {
    const wil::unique_hfile reader(
        CreateFileW((name / MockKey().key).c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    ASSERT_TRUE(reader);
    const Result<CacheCleared> cleared = ClearSymbolCache(cache, false, {});
    ASSERT_TRUE(cleared) << cleared.error().ToString();
    EXPECT_EQ(cleared->removed, 1U);
  }
  EXPECT_TRUE(fs::is_empty(name / MockKey().key));
  EXPECT_TRUE(ClearSymbolCache(cache, false, {}));
  EXPECT_FALSE(fs::exists(name));
}

TEST(SymbolDownloaderTest, ACacheFolderIsRefusedWithItsReason) {
  for (const std::wstring& folder : {std::wstring(L"Symbols"), std::wstring(L"C:\\a;b")}) {
    const Result<std::wstring> prepared = PrepareSymbolCache(folder, false);
    ASSERT_FALSE(prepared);
    EXPECT_EQ(prepared.error().code(), static_cast<std::uint32_t>(ERROR_BAD_PATHNAME));
  }
}

// The engine with a downloader for `user` whose cache is `cache`: a copy of this program without
// its PDB names the function once the PDB is fetched into the cache, and the next lookup reads the
// cache without asking again.
void FetchThenReadTheCache(const fs::path& cache, bool chosen,
                           std::shared_ptr<const native::RunUser> user) {
  const auto server = std::make_shared<Server>();
  const fs::path program = ValueOf(native::ExecutablePath()).value_or(std::wstring());
  server->body = ReadAll(fs::path(program).replace_extension(L".pdb"));
  ASSERT_FALSE(server->body.empty());
  const test_support::ScopedTempDir copies;
  const fs::path copy = copies.path() / program.filename();
  fs::copy_file(program, copy);
  ASSERT_FALSE(fs::exists(fs::path(copy).replace_extension(L".pdb")));

  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  SymbolDownloader downloader(
      workers, log, std::make_unique<FakeTransport>(server),
      {.server = std::wstring(kServer), .cache = cache.wstring(), .chosen = chosen},
      std::move(user));
  const std::unique_ptr<SymbolEngine> engine = MakeSymbolEngine(
      native::SymbolSession::Open(ProgramFolder().wstring(), native::QueryKitsFeedback()), workers,
      log, &downloader);
  // Before the engine and the downloader go, on every path.
  const auto shutdown =
      wil::scope_exit([&workers] { workers.Shutdown(workers::Trigger::kRunEnd); });
  const auto find = [&engine, &copies] {
    Result<native::FoundSymbol> result = std::unexpected(Error::Win32(ERROR_TIMEOUT, L""));
    std::binary_semaphore arrived{0};
    SymbolQuery query = TargetQuery();
    query.image = (fs::path(copies.path()) / fs::path(query.image).filename()).wstring();
    engine->Find(std::move(query), [&](Result<native::FoundSymbol> found) {
      result = std::move(found);
      arrived.release();
    });
    EXPECT_TRUE(arrived.try_acquire_for(kBound));
    return result;
  };
  EXPECT_NE(symbol_target::NamedFunction(1), 0);
  for (int round = 0; round < 2; ++round) {
    const Result<native::FoundSymbol> found = find();
    ASSERT_TRUE(found) << found.error().ToString();
    EXPECT_EQ(found->source, native::SymbolSource::kPdb);
    EXPECT_EQ(found->name, kTargetName);
    EXPECT_TRUE(fs::path(found->pdb).wstring().starts_with(cache.wstring())) << found->pdb;
  }
  EXPECT_EQ(server->urls.size(), 1U);
}

TEST(SymbolDownloaderTest, TheEngineFetchesAMissingPdbAndReadsItFromTheCache) {
  const test_support::ScopedTempDir dir;
  FetchThenReadTheCache(dir.path() / L"Symbols", false, nullptr);
}

// A shared cache folder that is not the user's, in a run as administrator.
TEST(SymbolDownloaderTest, TheEngineUsesAChosenCacheThatIsNotTheUsers) {
  const test_support::ScopedTempDir dir;
  const fs::path cache = dir.path() / L"Symbols";
  fs::create_directory(cache);
  auto user = std::make_shared<test_support::FakeRunUser>();
  user->elevated = true;
  FetchThenReadTheCache(cache, true, user);
  std::size_t made = 0;
  for (const auto& entry : fs::recursive_directory_iterator(cache)) {
    ++made;
    const std::vector<test_support::AclEntry> entries = test_support::EntriesOf(entry.path());
    EXPECT_FALSE(entries.empty()) << entry.path();
    EXPECT_TRUE(std::ranges::all_of(entries, &test_support::AclEntry::inherited)) << entry.path();
  }
  EXPECT_EQ(made, 3U) << "<name>, <key> and the PDB";
}

// A failed thread start answers the requests waiting then, once each; one that a `done` makes
// meanwhile waits for the next Find instead of keeping the caller's thread answering.
TEST(SymbolDownloaderTest, ARequestMadeWhileFailuresAreAnsweredWaits) {
  std::atomic<bool> armed{true};
  std::function<void()> ask_b;
  Harness harness(ProgramFolder().wstring(), {.before_thread_start = [&armed, &ask_b] {
                    if (armed.exchange(false)) {
                      ask_b();
                    }
                    throw std::runtime_error("planted thread failure");
                  }});
  std::atomic<int> answers_b{0};
  std::atomic<int> answers_c{0};
  ask_b = [&] {
    harness.engine().Find(TargetQuery(), [&](const Result<native::FoundSymbol>& result) {
      EXPECT_FALSE(result);
      ++answers_b;
      // Asks again at once, as U2's caller did.
      harness.engine().Find(
          TargetQuery(), [&answers_c](const Result<native::FoundSymbol>& /*r*/) { ++answers_c; });
    });
  };
  EXPECT_THROW(harness.engine().Find(TargetQuery(), [](const auto& /*result*/) {}),
               std::runtime_error);
  EXPECT_EQ(answers_b.load(), 1);
  EXPECT_EQ(answers_c.load(), 0) << "C waits for the next Find";
}

}  // namespace
}  // namespace qi::enrich
