// The symbol downloader over a fake transport and a cache in a temporary folder: a download kept
// only when it is the PDB asked for, no request without a server, one download at a time, joined
// requests, Cancel and the shutdown during a transfer that never ends, and what the hold refuses.

#include "qi/enrich/symbol_downloader.h"

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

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
#include "qi/native/symbols.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "rename_probe.h"
#include "symbol_download_fakes.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

using testing::IsRefused;
using testing::RenameAndBack;
using testing::RenamesWithin;

// While `hold` lives, the mock PDB in `cache` refuses a rename and a delete, and its key, name and
// cache folders a rename; once `hold` is released, each renames.
void ExpectHeldThenFree(const fs::path& cache, std::shared_ptr<const void> hold) {
  EXPECT_TRUE(hold != nullptr);
  const PdbKey pdb = MockKey();
  const fs::path name = cache / pdb.name;
  const fs::path key = name / pdb.key;
  const fs::path file = key / pdb.name;
  for (const fs::path& path : {file, key, name, cache}) {
    const DWORD error = RenameAndBack(path);
    EXPECT_TRUE(IsRefused(error)) << path << ": " << error;
  }
  const DWORD delete_error = DeleteFileW(file.c_str()) == FALSE ? GetLastError() : 0;
  EXPECT_TRUE(IsRefused(delete_error)) << delete_error;
  hold.reset();
  // The fetch's own copy of the hold closes just after its answer.
  EXPECT_TRUE(RenamesWithin(file, kQuick));
  for (const fs::path& path : {key, name, cache}) {
    EXPECT_EQ(RenameAndBack(path), DWORD{0}) << path;
  }
}

TEST(SymbolDownloaderTest, KeepsTheCheckedPdbAndReadsItFromTheCacheAfter) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  const PdbKey pdb = MockKey();
  Answer first;
  static_cast<void>(downloads.downloader().Fetch(pdb, downloads.config(), first.Done()));
  ASSERT_TRUE(first.Wait());
  ASSERT_TRUE(first.result) << first.result.error().ToString();
  EXPECT_TRUE(first.result->downloaded);
  EXPECT_EQ(first.result->size, server->body.size());
  const fs::path kept = fs::path(L"mock.pdb") / pdb.key / L"mock.pdb";
  EXPECT_EQ(downloads.Files(), std::vector<fs::path>{kept}) << "no partial file left";
  EXPECT_EQ(fs::path(first.result->folder), downloads.cache() / L"mock.pdb" / pdb.key);
  EXPECT_EQ(server->urls, std::vector<std::wstring>{std::wstring(kServer) + L"/mock.pdb/" +
                                                    pdb.key + L"/mock.pdb"});
  const std::optional<FetchedPdb> cached = downloads.downloader().Cached(pdb);
  EXPECT_EQ(cached.transform([](const FetchedPdb& found) { return found.folder; }),
            std::optional(first.result->folder));
  EXPECT_TRUE(cached.has_value() && cached->hold != nullptr);
  EXPECT_EQ(native::HasOwnerOnlyAcl(downloads.cache().wstring()), Result<bool>(true));

  Answer second;
  static_cast<void>(downloads.downloader().Fetch(pdb, downloads.config(L""), second.Done()));
  ASSERT_TRUE(second.Wait());
  ASSERT_TRUE(second.result) << second.result.error().ToString();
  EXPECT_FALSE(second.result->downloaded);
  EXPECT_EQ(server->urls.size(), 1U);
}

TEST(SymbolDownloaderTest, WithoutAServerNothingIsAsked) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer answer;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(L""), answer.Done()));
  ASSERT_TRUE(answer.Wait());
  ASSERT_FALSE(answer.result);
  EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_FILE_NOT_FOUND));
  EXPECT_TRUE(server->urls.empty());
}

TEST(SymbolDownloaderTest, AnotherPdbOrNoPdbIsNotKept) {
  const auto server = std::make_shared<Server>();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  pe::PdbGuid other = kMockPdbGuid;
  other.front() = std::byte{0};
  for (const auto& body :
       {BuildPdb({.guid = other}), BuildPdb({.info_age = kMockPdbAge + 1, .dbi_age = 1}),
        std::vector<std::byte>(4096, std::byte{'m'})}) {
    server->body = body;
    Answer answer;
    static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done()));
    ASSERT_TRUE(answer.Wait());
    ASSERT_FALSE(answer.result);
    EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_INVALID_DATA));
    EXPECT_TRUE(downloads.Files().empty());
  }
  EXPECT_EQ(downloads.log().Count(L"WARN downloaded PDB not kept: "), 3U);
}

// Another PDB under the right key, as a store another program filled can hold: deleted and
// downloaded again.
TEST(SymbolDownloaderTest, AnotherPdbInTheCacheIsReplaced) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer first;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), first.Done()));
  ASSERT_TRUE(first.Wait());
  ASSERT_TRUE(first.result) << first.result.error().ToString();
  pe::PdbGuid other = kMockPdbGuid;
  other.front() = std::byte{0};
  const std::vector<std::byte> wrong = BuildPdb({.guid = other});
  first.result->hold.reset();  // The held PDB is shared for read only.
  {
    std::ofstream file(fs::path(first.result->folder) / L"mock.pdb",
                       std::ios::binary | std::ios::trunc);
    for (const std::byte b : wrong) {
      file.put(static_cast<char>(b));
    }
  }
  EXPECT_FALSE(downloads.downloader().Cached(MockKey())) << "checked, not trusted";
  Answer second;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), second.Done()));
  ASSERT_TRUE(second.Wait());
  ASSERT_TRUE(second.result) << second.result.error().ToString();
  EXPECT_TRUE(second.result->downloaded);
  EXPECT_EQ(server->urls.size(), 2U);
  EXPECT_TRUE(downloads.downloader().Cached(MockKey()));
}

TEST(SymbolDownloaderTest, ANotFoundOrAFailureLeavesNothing) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  for (const Server::Mode mode : {Server::Mode::kNotFound, Server::Mode::kFail}) {
    server->mode = mode;
    Answer answer;
    static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done()));
    ASSERT_TRUE(answer.Wait());
    ASSERT_FALSE(answer.result);
    EXPECT_EQ(answer.result.error().code(),
              static_cast<std::uint32_t>(mode == Server::Mode::kNotFound ? ERROR_FILE_NOT_FOUND
                                                                         : ERROR_BAD_NET_RESP));
    EXPECT_TRUE(downloads.Files().empty());
  }
}

// A transfer that never ends: Cancel answers at once, the transfer stops and its file goes.
TEST(SymbolDownloaderTest, CancelEndsATransferThatNeverEnds) {
  const auto server = ServingMockPdb();
  server->mode = Server::Mode::kHang;
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer answer;
  const std::uint64_t id =
      downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done());
  ASSERT_TRUE(server->entered.try_acquire_for(kBound));
  const auto start = Clock::now();
  downloads.downloader().Cancel(id);
  ASSERT_TRUE(answer.Wait(kQuick));
  ASSERT_FALSE(answer.result);
  EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  EXPECT_LT(Clock::now() - start, kQuick);
  // The task ends after the answer: wait for its stop, then for the next request to run.
  {
    const std::scoped_lock lock(server->mutex);
    server->mode = Server::Mode::kServe;
  }
  Answer after;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), after.Done()));
  ASSERT_TRUE(after.Wait());
  EXPECT_TRUE(after.result);
  EXPECT_EQ(server->stopped.load(), 1);
  EXPECT_EQ(downloads.Files().size(), 1U) << "the canceled transfer's partial file is gone";
}

TEST(SymbolDownloaderTest, ARequestForTheSamePdbJoinsAndOthersWait) {
  const auto server = ServingMockPdb();
  server->mode = Server::Mode::kHang;
  Downloads downloads(std::make_unique<FakeTransport>(server));
  const PdbKey first = MockKey();
  const PdbKey second =
      KeyOf({.guid = kMockPdbGuid, .age = kMockPdbAge, .name = "other.pdb"}).value();
  Answer joined_a;
  Answer joined_b;
  Answer other;
  const std::uint64_t a = downloads.downloader().Fetch(first, downloads.config(), joined_a.Done());
  static_cast<void>(downloads.downloader().Fetch(first, downloads.config(), joined_b.Done()));
  static_cast<void>(downloads.downloader().Fetch(second, downloads.config(), other.Done()));
  ASSERT_TRUE(server->entered.try_acquire_for(kBound));
  // The first waiter leaves; the transfer goes on for the second.
  downloads.downloader().Cancel(a);
  ASSERT_TRUE(joined_a.Wait(kQuick));
  {
    const std::scoped_lock lock(server->mutex);
    server->release = true;
  }
  server->changed.notify_all();
  ASSERT_TRUE(joined_b.Wait());
  ASSERT_TRUE(other.Wait());
  EXPECT_TRUE(joined_b.result);
  // other.pdb gets the mock PDB, whose name differs but whose GUID and age match: kept.
  EXPECT_TRUE(other.result);
  const std::scoped_lock lock(server->mutex);
  EXPECT_EQ(server->urls.size(), 2U) << "one transfer per PDB";
  EXPECT_EQ(server->most_running, 1) << "one at a time";
}

// Shutdown step 2 stops a transfer in progress, and step 3 joins its thread within the bound.
TEST(SymbolDownloaderTest, TheShutdownEndsATransferThatNeverEnds) {
  const auto server = ServingMockPdb();
  server->mode = Server::Mode::kHang;
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer answer;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), answer.Done()));
  ASSERT_TRUE(server->entered.try_acquire_for(kBound));
  const auto start = Clock::now();
  downloads.workers().Shutdown(workers::Trigger::kRunEnd);
  EXPECT_LT(Clock::now() - start, workers::kDefaultJoinBound);
  EXPECT_EQ(server->stopped.load(), 1);
  ASSERT_TRUE(answer.Wait(kQuick));
  EXPECT_EQ(answer.result.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  EXPECT_EQ(downloads.log().Count(L"WARN "), 0U);
  EXPECT_TRUE(downloads.Files().empty());
}

// A download, a cache hit and Cached(): the hold alone keeps the PDB and its folders in place.
TEST(SymbolDownloaderTest, TheHeldPdbAndItsFoldersRefuseRenameAndDelete) {
  const auto server = ServingMockPdb();
  Downloads downloads(std::make_unique<FakeTransport>(server));
  Answer downloaded;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), downloaded.Done()));
  ASSERT_TRUE(downloaded.Wait());
  ASSERT_TRUE(downloaded.result) << downloaded.result.error().ToString();
  EXPECT_TRUE(downloaded.result->downloaded);
  ExpectHeldThenFree(downloads.cache(), std::move(downloaded.result->hold));

  Answer cached;
  static_cast<void>(downloads.downloader().Fetch(MockKey(), downloads.config(), cached.Done()));
  ASSERT_TRUE(cached.Wait());
  ASSERT_TRUE(cached.result) << cached.result.error().ToString();
  EXPECT_FALSE(cached.result->downloaded);
  ExpectHeldThenFree(downloads.cache(), std::move(cached.result->hold));

  std::optional<FetchedPdb> found = downloads.downloader().Cached(MockKey());
  ExpectHeldThenFree(downloads.cache(), found ? std::move(found->hold) : nullptr);
  EXPECT_EQ(server->urls.size(), 1U);
  const fs::path file = downloads.cache() / L"mock.pdb" / MockKey().key / L"mock.pdb";
  EXPECT_TRUE(DeleteFileW(file.c_str()) != FALSE) << GetLastError();
}

}  // namespace
}  // namespace qi::enrich
