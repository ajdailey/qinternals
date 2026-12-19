// TableReport: the watch logs a table that starts failing at WARN once and one that reads again at
// INFO; a one-shot snapshot logs its failed tables at DEBUG only.

#include "endpoint_table_report.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "qi/common/error.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/recording_log_sink.h"

namespace qi::services {
namespace {

constexpr std::uint32_t kErrorAccessDenied = 5;

[[nodiscard]] snapshot::EndpointSnapshot Udp6Failed() {
  snapshot::EndpointSnapshot taken;
  taken.failures.push_back({.family = snapshot::EndpointFamily::kUdp6,
                            .error = Error::Win32(kErrorAccessDenied, L"mock table")});
  return taken;
}

TEST(EndpointTableReportTest, TheWatchLogsEachChangeOnce) {
  test_support::RecordingLogSink log;
  detail::TableReport report(log);
  report.NoteWatched(Udp6Failed());
  report.NoteWatched(Udp6Failed());
  EXPECT_EQ(log.Count(L"WARN the UDP IPv6 endpoint table could not be read: mock table"), 1U);
  report.NoteWatched({});
  report.NoteWatched({});
  EXPECT_EQ(log.Count(L"INFO the UDP IPv6 endpoint table reads again"), 1U);
  EXPECT_EQ(log.Lines().size(), 2U);
}

// qi network prints the failure on stderr after the rows; a WARN would reach stderr before them.
TEST(EndpointTableReportTest, AOneShotSnapshotLogsAtDebugOnly) {
  test_support::RecordingLogSink log;
  detail::TableReport report(log);
  report.NoteTaken(Udp6Failed());
  EXPECT_EQ(log.Lines().size(), 1U);
  EXPECT_EQ(log.Count(L"DEBUG the UDP IPv6 endpoint table could not be read: mock table"), 1U);
  // The watch's state is its own: its first failure still logs a WARN.
  report.NoteWatched(Udp6Failed());
  EXPECT_EQ(log.Count(L"WARN "), 1U);
}

}  // namespace
}  // namespace qi::services
