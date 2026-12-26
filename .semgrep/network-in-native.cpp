// ruleid: network-in-native
#include <winhttp.h>
// ruleid: network-in-native
#include <WinSock2.h>
// ruleid: network-in-native
#include <ws2tcpip.h>
// ruleid: network-in-native
#include <urlmon.h>
// ok: network-in-native
#include "qi/native/https_get.h"

void Bad() {
  // ruleid: network-in-native
  const HINTERNET session = WinHttpOpen(agent, access, nullptr, nullptr, 0);
  // ruleid: network-in-native
  WSAStartup(version, &data);
  // ruleid: network-in-native
  InternetOpenUrlW(session, url, nullptr, 0, 0, 0);
  // ruleid: network-in-native
  URLDownloadToFileW(nullptr, url, path, 0, nullptr);
}

void Good() {
  // ok: network-in-native
  const auto page = native::HttpsGet(request, stop);
  // ok: network-in-native
  Log(L"WinHttpOpen({})", agent);
  // ok: network-in-native
  // A comment may name WinHttpOpen(.
}
