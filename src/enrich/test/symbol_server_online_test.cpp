// The Internet: ntdll.pdb of this system's ntdll.dll from Microsoft's symbol server, checked, kept
// in a cache, and read by a lookup of NtClose.

#include <gtest/gtest.h>
#include <wil/resource.h>
#include <windows.h>

#include <chrono>
#include <memory>
#include <semaphore>
#include <string>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/symbol_downloader.h"
#include "qi/enrich/symbol_engine.h"
#include "qi/enrich/symbol_server.h"
#include "qi/native/kits_feedback.h"
#include "qi/native/symbols.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "qi/workers/workers.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

TEST(SymbolServerOnlineTest, DownloadsNtdllPdbAndNamesNtClose) {
  const Result<native::ImageAddress> ntclose = native::ExportAddress(L"ntdll.dll", "NtClose");
  ASSERT_TRUE(ntclose) << ntclose.error().ToString();
  const Result<PdbKey> pdb = ReadPdbKey(ntclose->image);
  ASSERT_TRUE(pdb) << pdb.error().ToString();

  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const test_support::ScopedTempDir cache;
  const SymbolServerConfig config{.server = std::wstring(kMicrosoftSymbolServer),
                                  .cache = (cache.path() / L"Symbols").wstring()};
  SymbolDownloader downloader(workers, log, MakeHttpsTransport(), config);
  const std::unique_ptr<SymbolEngine> engine = MakeSymbolEngine(
      native::SymbolSession::Open(ProgramFolder().wstring(), native::QueryKitsFeedback()), workers,
      log, &downloader);
  const auto shutdown =
      wil::scope_exit([&workers] { workers.Shutdown(workers::Trigger::kRunEnd); });

  Result<FetchedPdb> fetched = std::unexpected(Error::Win32(ERROR_TIMEOUT, L"no answer"));
  std::binary_semaphore arrived{0};
  static_cast<void>(downloader.Fetch(*pdb, config, [&](Result<FetchedPdb> result) {
    fetched = std::move(result);
    arrived.release();
  }));
  ASSERT_TRUE(arrived.try_acquire_for(kBound));
  ASSERT_TRUE(fetched) << fetched.error().ToString();
  EXPECT_TRUE(fetched->downloaded);
  EXPECT_GT(fetched->size, 0U);

  Result<native::FoundSymbol> found = std::unexpected(Error::Win32(ERROR_TIMEOUT, L"no answer"));
  engine->Find({.image = ntclose->image, .rva = ntclose->rva},
               [&](Result<native::FoundSymbol> result) {
                 found = std::move(result);
                 arrived.release();
               });
  ASSERT_TRUE(arrived.try_acquire_for(kBound));
  ASSERT_TRUE(found) << found.error().ToString();
  EXPECT_EQ(found->source, native::SymbolSource::kPdb);
  EXPECT_TRUE(found->name.ends_with(L"Close")) << found->name;
  EXPECT_EQ(found->offset, 0U);
}

}  // namespace
}  // namespace qi::enrich
