#pragma once

#include <string>

#include "qi/native/endpoints.h"

namespace qi::native {

// The name a DNS reverse lookup of `address` asks for: "4.3.2.1.in-addr.arpa" for 1.2.3.4 and for
// ::ffff:1.2.3.4, and an IPv6 address's 32 hexadecimal digits, last first, under "ip6.arpa".
[[nodiscard]] std::wstring ReverseName(const IpEndpoint& address);

}  // namespace qi::native
