// QueryDnsHostName against this computer's DNS server: needs the Internet, so the online lane only.

#include <gtest/gtest.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <random>
#include <stop_token>
#include <string>

#include "qi/native/endpoints.h"

namespace qi::native {
namespace {

constexpr std::chrono::seconds kBound{30};
constexpr int kQueries = 20;
constexpr IpEndpoint kDocumentation{.ipv6 = false, .address = {198, 51, 100, 1}};  // TEST-NET-2.
constexpr IpEndpoint kBenchmark{.ipv6 = false, .address = {198, 18}};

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
  const Result<std::wstring> name = QueryDnsHostName(kDocumentation, kBound, std::stop_token());
  ASSERT_FALSE(name);
  EXPECT_NE(name.error().code(), DWORD{WAIT_TIMEOUT});
}

// At a bound of 0 a query that has to ask the server is given up. The addresses are random ones of
// 198.18.0.0/15, which is for benchmarks and has no names, so no earlier run left an answer in the
// DNS cache. An answer can still come before the first look at the clock, so one of them is enough.
TEST(DnsNamesOnlineTest, AQueryPastItsBoundIsCanceled) {
  std::random_device random;
  int timeouts = 0;
  for (int i = 0; i < kQueries; ++i) {
    IpEndpoint address = kBenchmark;
    address.address.at(2) = static_cast<std::uint8_t>(random());
    address.address.at(3) = static_cast<std::uint8_t>(random());
    const Result<std::wstring> name =
        QueryDnsHostName(address, std::chrono::milliseconds{0}, std::stop_token());
    ASSERT_FALSE(name);
    timeouts += name.error().code() == DWORD{WAIT_TIMEOUT} ? 1 : 0;
  }
  EXPECT_GT(timeouts, 0);
}

}  // namespace
}  // namespace qi::native
