// The Merger's network rows.

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "merge_rig.h"
#include "qi/capture/event.h"
#include "qi/capture/raw_record.h"

namespace qi::capture {
namespace {

using test::BothOrders;
using test::kT;
using test::Make;
using test::Rec;
using test::Row;

TEST(MergeNetworkTest, ARowHasBothEndpointsAndTheSize) {
  constexpr std::uint32_t kPorts = (50312U << 16U) | 443U;
  constexpr std::uint32_t kBytes = 40;
  Rec send = Make(Operation::kTcpSend, Source::kNetwork, kT);
  send.record.size = kBytes;
  send.record.info = kPorts;
  send.record.flags = record_flag::kAnsiName;  // The rig's narrow form: one byte per character.
  send.name = std::wstring{L'\x7F', L'\0', L'\0', L'\x01'};
  send.detail = std::wstring{L'\x02C0', L'\x0A00'};  // C0 02 00 0A, as UTF-16 units.
  const std::vector<Row> rows = BothOrders({send});
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows.at(0).event.kind, EventKind::kTcpSend);
  EXPECT_EQ(rows.at(0).path, L"127.0.0.1:50312 -> 192.2.0.10:443");
  EXPECT_EQ(rows.at(0).event.size, kBytes);
}

}  // namespace
}  // namespace qi::capture
