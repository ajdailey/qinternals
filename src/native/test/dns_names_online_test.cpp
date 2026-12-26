// QueryDnsHostName against this computer's DNS server: needs the Internet, so the online lane only.

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <stop_token>
#include <string>

#include "qi/native/endpoints.h"

namespace qi::native {
namespace {

constexpr std::chrono::seconds kBound{30};
constexpr std::uint8_t kLastHost = 20;
constexpr IpEndpoint kDocumentation{.ipv6 = false, .address = {198, 51, 100}};

// A TEST-NET-2 address: nobody has it.
[[nodiscard]] IpEndpoint Documentation(std::uint8_t host) {
  IpEndpoint address = kDocumentation;
  address.address.at(3) = host;
  return address;
}

TEST(DnsNamesOnlineTest, APublicAddressHasItsName) {
  const Result<std::wstring> v4 =
      QueryDnsHostName({.ipv6 = false, .address = {8, 8, 8, 8}}, kBound, std::stop_token());
  ASSERT_TRUE(v4) << v4.error().ToString();
  EXPECT_EQ(*v4, L"dns.google");
  const Result<std::wstring> v6 = QueryDnsHostName(
      {.ipv6 = true,
       .address = {0x20, 0x01, 0x48, 0x60, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88}},
      kBound, std::stop_token());
  ASSERT_TRUE(v6) << v6.error().ToString();
  EXPECT_EQ(*v6, L"dns.google");
}

TEST(DnsNamesOnlineTest, AnAddressWithoutANameEndsBeforeTheBound) {
  const Result<std::wstring> name = QueryDnsHostName(Documentation(1), kBound, std::stop_token());
  ASSERT_FALSE(name);
  EXPECT_NE(name.error().code(), DWORD{WAIT_TIMEOUT});
}

// Each query is canceled in flight, or has just been answered: either way it returns an error.
TEST(DnsNamesOnlineTest, AQueryPastItsBoundIsCanceled) {
  for (std::uint8_t host = 2; host <= kLastHost; ++host) {
    EXPECT_FALSE(
        QueryDnsHostName(Documentation(host), std::chrono::milliseconds{0}, std::stop_token()));
  }
}

}  // namespace
}  // namespace qi::native
