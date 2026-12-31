// The sort by what was checked of the processes' files.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"
#include "qi/snapshot/arrange.h"
#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/file_facts_map.h"
#include "qi/snapshot/process_snapshot.h"

namespace qi::snapshot {
namespace {

constexpr ProcessKey kTrusted{.pid = 100, .create_time = 1};
constexpr ProcessKey kUntrusted{.pid = 200, .create_time = 2};
constexpr ProcessKey kUnchecked{.pid = 300, .create_time = 3};

[[nodiscard]] std::shared_ptr<const enrich::FileFacts> Signed(enrich::Verdict verdict,
                                                              const std::wstring& signer) {
  return std::make_shared<const enrich::FileFacts>(
      enrich::FileFacts{.signature = enrich::Signature{.verdict = verdict, .signer = signer}});
}

[[nodiscard]] std::vector<std::uint32_t> Pids(const ArrangeRequest& request) {
  const ArrangedRows arranged = Arrange(request);
  std::vector<std::uint32_t> pids;
  pids.reserve(arranged.rows.size());
  for (const ArrangedRow& row : arranged.rows) {
    pids.push_back(arranged.Process(row).key.pid);
  }
  return pids;
}

// The files without a trusted signature first, by verdict, then the signers by name, and a file not
// checked last in both directions. Only the facts for the sort count, not newer ones.
TEST(ProcessArrangementTest, TheSignerColumnPutsTheUntrustedFilesFirst) {
  auto processes = std::make_shared<ProcessSnapshot>();
  for (const ProcessKey& key : {kTrusted, kUntrusted, kUnchecked}) {
    ProcessRow row;
    row.key = key;
    row.name = L"mock.exe";
    processes->rows.push_back(row);
  }
  ArrangeRequest request;
  request.processes = processes;
  request.order = {.layout = ProcessLayout::kFlat, .column = ProcessColumn::kSigner};
  request.files = std::make_shared<const FileFactsMap>(
      FileFactsMap{{{.process = kUnchecked}, Signed(enrich::Verdict::kVerified, L"mock a")}});
  request.sort_files = std::make_shared<const FileFactsMap>(
      FileFactsMap{{{.process = kTrusted}, Signed(enrich::Verdict::kVerified, L"mock b")},
                   {{.process = kUntrusted}, Signed(enrich::Verdict::kNotTrusted, L"mock a")}});
  EXPECT_EQ(Pids(request), (std::vector{kUntrusted.pid, kTrusted.pid, kUnchecked.pid}));
  request.order.direction = SortDirection::kDescending;
  EXPECT_EQ(Pids(request), (std::vector{kTrusted.pid, kUntrusted.pid, kUnchecked.pid}));

  // An image not fully compared is not among the trusted ones, whatever its signer.
  request.order.direction = SortDirection::kAscending;
  request.sort_files = std::make_shared<const FileFactsMap>(
      FileFactsMap{{{.process = kTrusted}, Signed(enrich::Verdict::kVerified, L"mock a")},
                   {{.process = kUntrusted}, Signed(enrich::Verdict::kPartlyCompared, L"mock b")}});
  EXPECT_EQ(Pids(request), (std::vector{kUntrusted.pid, kTrusted.pid, kUnchecked.pid}));
}

}  // namespace
}  // namespace qi::snapshot
