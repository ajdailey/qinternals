// The names of DNS reverse lookups, and QueryDnsHostName stopped before it asks. No test uses the
// network.

#include "reverse_name.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string>

#include "qi/native/endpoints.h"

namespace qi::native {
namespace {

constexpr std::chrono::seconds kBound{30};
constexpr std::uint32_t kErrorCancelled = 1223;

TEST(ReverseNameTest, AnIpv4AddressIsReversedByByte) {
  EXPECT_EQ(ReverseName({.ipv6 = false, .address = {198, 51, 100, 7}}),
            L"7.100.51.198.in-addr.arpa");
  EXPECT_EQ(ReverseName({.ipv6 = false, .address = {255, 0, 0, 1}}), L"1.0.0.255.in-addr.arpa");
}

TEST(ReverseNameTest, AnIpv4MappedAddressIsAskedForAsIpv4) {
  EXPECT_EQ(ReverseName({.ipv6 = true,
                         .address = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 198, 51, 100, 7}}),
            L"7.100.51.198.in-addr.arpa");
}

TEST(ReverseNameTest, AnIpv6AddressIsReversedByHexadecimalDigit) {
  // 2001:db8::567:89ab, the example of RFC 3596.
  EXPECT_EQ(ReverseName({.ipv6 = true,
                         .address = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0x05, 0x67,
                                     0x89, 0xAB}}),
            L"b.a.9.8.7.6.5.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.8.b.d.0.1.0.0.2.ip6.arpa");
}

TEST(DnsNameTest, AStoppedLookupSendsNoQuery) {
  std::stop_source stop;
  stop.request_stop();
  const Result<std::wstring> name =
      QueryDnsHostName({.ipv6 = false, .address = {198, 51, 100, 7}}, kBound, stop.get_token());
  ASSERT_FALSE(name);
  EXPECT_EQ(name.error().code(), kErrorCancelled);
}

}  // namespace
}  // namespace qi::native
