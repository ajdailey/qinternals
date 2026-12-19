// Session names: the name SessionName writes reads back, and ParseSessionName refuses every name
// CleanStale must leave alone.

#include "qi/etw/session_name.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "qi/common/process_key.h"

namespace qi::etw {
namespace {

constexpr ProcessKey kOwner{.pid = 4242, .create_time = 134421295378823740};

TEST(SessionNameTest, TheNameReadsBack) {
  const std::wstring name = SessionName(L"network", kOwner);
  EXPECT_EQ(name, L"QInternals-network-4242-134421295378823740");
  EXPECT_EQ(ParseSessionName(name), (SessionOwner{.kind = L"network", .owner = kOwner}));
}

TEST(SessionNameTest, TheLargestNumbersReadBack) {
  EXPECT_EQ(ParseSessionName(L"QInternals-capture-4294967295-18446744073709551615"),
            (SessionOwner{.kind = L"capture",
                          .owner = ProcessKey{.pid = UINT32_MAX, .create_time = UINT64_MAX}}));
}

TEST(SessionNameTest, OtherNamesAreRefused) {
  for (const std::wstring_view name : {
           L"QInternals-Boot",
           L"QInternals-Test-12-0",      // Not lower case: the native admin tests' sessions.
           L"QInternals-network-12",     // No create time.
           L"QInternals--12-5",          // No kind.
           L"QInternals-net2-12-5",      // A digit in the kind.
           L"QInternals-network-012-5",  // A leading zero.
           L"QInternals-network-12-05",
           L"QInternals-network-+12-5",   // A sign.
           L"QInternals-network-12-",     // An empty number.
           L"QInternals-network-12-5-6",  // A part too many.
           L"QInternals-network-4294967296-5",
           L"QInternals-network-12-18446744073709551616",
           L"Other-network-12-5",
           L"qinternals-network-12-5",
       }) {
    EXPECT_EQ(ParseSessionName(name), std::nullopt) << std::wstring(name);
  }
}

}  // namespace
}  // namespace qi::etw
