#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <stop_token>
#include <string>

#include "qi/common/expected.h"

namespace qi::native {

inline constexpr std::chrono::milliseconds kHttpsConnectLimit{15000};
inline constexpr std::chrono::milliseconds kHttpsReceiveLimit{30000};
inline constexpr std::uint64_t kHttpsMaxSize = std::uint64_t{2} << 30U;  // 2 GiB.
inline constexpr std::uint32_t kHttpsMaxRedirects = 5;

// What one HttpsGet may take.
struct HttpsLimits {
  // Name resolution and each connection. Not named connect: the UI-thread bans deprecate it.
  std::chrono::milliseconds connect_time = kHttpsConnectLimit;
  // Each wait for the reply or a part.
  std::chrono::milliseconds receive_time = kHttpsReceiveLimit;
  std::uint64_t max_size = kHttpsMaxSize;
  std::uint32_t max_redirects = kHttpsMaxRedirects;
};

enum class HttpsStatus : std::uint8_t {
  kOk,        // 200: the body went to the sink.
  kNotFound,  // 404.
};

// Takes the body, one part at a time, in order; a failure ends the transfer with that failure.
using HttpsBodySink = std::function<Result<void>(std::span<const std::byte> part)>;

struct HttpsRequest {
  std::wstring url;         // https:// only.
  std::wstring user_agent;  // The only header that names the program.
  HttpsLimits limits{};
};

// GET of `request.url` through WinHTTP in asynchronous mode, waited for on the calling thread,
// through the proxy the system sets (WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY). No credentials are sent
// and none asked for, no cookie is kept, and a redirect is followed to an https:// address only, at
// most `limits.max_redirects` times. A stop request wakes the waiting worker, which closes the
// request: the send, the wait for the reply and each read end at once, waiting for a server or not.
// The stop callback calls no WinHTTP function, so a stop requested on the UI thread does not
// block. Only the calling thread closes a handle. Blocks: call it from a worker.
//
// Fails with ERROR_CANCELLED after a stop request; ERROR_INVALID_PARAMETER for a URL that is not
// https://; ERROR_ACCESS_DENIED for a 401 or 407; ERROR_FILE_TOO_LARGE for a body over
// `limits.max_size`; ERROR_BAD_NET_RESP for another status, a redirect refused among them;
// WinHTTP's error (ERROR_WINHTTP_TIMEOUT, ERROR_WINHTTP_NAME_NOT_RESOLVED, a TLS failure,
// ERROR_WINHTTP_REDIRECT_FAILED past the redirect limit) naming the call; or the sink's. No error
// names the host, so it can be logged: the log goes into the diagnostics bundle.
[[nodiscard]] Result<HttpsStatus> HttpsGet(const HttpsRequest& request, const std::stop_token& stop,
                                           const HttpsBodySink& sink);

}  // namespace qi::native
