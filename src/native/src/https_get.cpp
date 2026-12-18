#include "qi/native/https_get.h"

#include <wil/resource.h>
#include <windows.h>
// winhttp.h needs windows.h first.
#include <winhttp.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qi::native {
namespace {

using unique_winhttp =
    wil::unique_any<HINTERNET, decltype(&WinHttpCloseHandle), WinHttpCloseHandle>;

constexpr DWORD kStatusOk = 200;
constexpr DWORD kStatusUnauthorized = 401;
constexpr DWORD kStatusNotFound = 404;
constexpr DWORD kStatusProxyAuthentication = 407;
constexpr DWORD kRedirectsFrom = 300;
constexpr DWORD kRedirectsTo = 399;
constexpr std::size_t kPartSize = std::size_t{64} << 10U;
// How long the worker waits for WinHTTP's last callback of a closed request before it leaves the
// shared state to the process rather than free it under a callback still to come. Under the
// shutdown's 5 s join bound, so a close at step 2 still ends within step 3.
constexpr std::chrono::seconds kClosingBound{4};

[[nodiscard]] Error Cancelled() { return Error::Win32(ERROR_CANCELLED, L"download canceled"); }

[[nodiscard]] DWORD LastCode() noexcept {
  const DWORD error = GetLastError();
  return error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
}

// A clamped timeout in milliseconds for WinHttpSetTimeouts.
[[nodiscard]] int Milliseconds(std::chrono::milliseconds value) noexcept {
  constexpr std::chrono::milliseconds kMax{0x7FFFFFFF};
  return static_cast<int>(std::min(value, kMax).count());
}

// What the request's status callback reports to the worker: WinHTTP's threads write it and the
// worker reads it, both under the mutex. The read buffer lives here, since a pending read writes it
// until its callback.
struct Exchange {
  std::mutex mutex;
  std::condition_variable_any changed;
  bool completed = false;  // The pending call has ended.
  DWORD error = 0;         // Its failure; 0 for success.
  DWORD read = 0;          // The bytes a read gave.
  bool closing = false;    // WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: no callback follows.
  std::vector<std::byte> part = std::vector<std::byte>(kPartSize);
};

void CALLBACK OnStatus(HINTERNET /*handle*/, DWORD_PTR context, DWORD status, void* information,
                       DWORD length) {
  // Every status is nonzero; a call without a context is not this request's.
  auto* exchange = status != 0 && context != 0 ? std::bit_cast<Exchange*>(context) : nullptr;
  if (exchange == nullptr) {
    return;
  }
  // Notified under the lock: after HANDLE_CLOSING the worker frees the exchange once it holds the
  // lock.
  const std::scoped_lock lock(exchange->mutex);
  switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
      exchange->completed = true;
      break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
      exchange->read = length;
      exchange->completed = true;
      break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: {
      WINHTTP_ASYNC_RESULT result{};
      if (information != nullptr && length >= sizeof(result)) {
        std::memcpy(&result, information, sizeof(result));
      }
      exchange->error = result.dwError != 0 ? result.dwError : ERROR_GEN_FAILURE;
      exchange->completed = true;
      break;
    }
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
      exchange->closing = true;
      break;
    default:
      return;
  }
  exchange->changed.notify_all();
}

// The request handle and its exchange. Only the worker closes the handle, in the destructor, then
// waits for WinHTTP's last callback before it frees the exchange.
class Request {
 public:
  Request() = default;
  Request(const Request&) = delete;
  Request& operator=(const Request&) = delete;
  Request(Request&&) = delete;
  Request& operator=(Request&&) = delete;
  ~Request() {
    if (handle_ == nullptr) {
      return;
    }
    static_cast<void>(WinHttpCloseHandle(handle_));
    if (!callback_set_) {
      return;
    }
    try {
      std::unique_lock lock(exchange_->mutex);
      if (exchange_->changed.wait_for(lock, kClosingBound, [this] { return exchange_->closing; })) {
        return;
      }
    } catch (...) {
      // A lock that failed: the callback's state is unknown, as past the bound.
      [[maybe_unused]] const Exchange* unknown = exchange_.release();
      return;
    }
    // A callback can still come: the exchange is left to the process rather than freed.
    [[maybe_unused]] const Exchange* left = exchange_.release();
  }

  [[nodiscard]] Result<void> Open(HINTERNET connection, const std::wstring& path) {
    handle_ = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (handle_ == nullptr) {
      return std::unexpected(Error::Win32(LastCode(), L"WinHttpOpenRequest"));
    }
    auto context = std::bit_cast<DWORD_PTR>(exchange_.get());
    if (WinHttpSetOption(handle_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) == 0) {
      return std::unexpected(Error::Win32(LastCode(), L"WinHttpSetOption(context)"));
    }
    if (WinHttpSetStatusCallback(
            handle_, OnStatus,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
            0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      return std::unexpected(Error::Win32(LastCode(), L"WinHttpSetStatusCallback"));
    }
    callback_set_ = true;
    return {};
  }

  [[nodiscard]] HINTERNET get() const noexcept { return handle_; }
  [[nodiscard]] Exchange& exchange() noexcept { return *exchange_; }

  // Starts a call: the next completion is its end.
  void Arm() {
    const std::scoped_lock lock(exchange_->mutex);
    exchange_->completed = false;
    exchange_->error = 0;
    exchange_->read = 0;
  }

  // Waits for the call started; ERROR_CANCELLED when `stop` comes first, the call's failure
  // naming `call`.
  [[nodiscard]] Result<DWORD> Await(const std::stop_token& stop, std::wstring_view call) {
    std::unique_lock lock(exchange_->mutex);
    if (!exchange_->changed.wait(lock, stop, [this] { return exchange_->completed; })) {
      return std::unexpected(Cancelled());
    }
    if (exchange_->error != 0) {
      return std::unexpected(Error::Win32(exchange_->error, std::wstring(call)));
    }
    return exchange_->read;
  }

 private:
  std::unique_ptr<Exchange> exchange_ = std::make_unique<Exchange>();
  HINTERNET handle_ = nullptr;
  bool callback_set_ = false;
};

// Starts `call` and waits for its end; a call that fails at once fails with its own error.
template <typename Call>
[[nodiscard]] Result<DWORD> Run(Request& request, const std::stop_token& stop,
                                std::wstring_view name, Call call) {
  if (stop.stop_requested()) {
    return std::unexpected(Cancelled());
  }
  request.Arm();
  if (call() == 0) {
    return std::unexpected(Error::Win32(LastCode(), std::wstring(name)));
  }
  return request.Await(stop, name);
}

[[nodiscard]] Result<void> SetOption(HINTERNET handle, DWORD option, DWORD value,
                                     std::wstring_view name) {
  if (WinHttpSetOption(handle, option, &value, sizeof(value)) == 0) {
    return std::unexpected(Error::Win32(LastCode(), std::format(L"WinHttpSetOption({})", name)));
  }
  return {};
}

// The status code of the response, its headers available.
[[nodiscard]] Result<DWORD> StatusOf(HINTERNET request) {
  DWORD status = 0;
  DWORD size = sizeof(status);
  if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                          WINHTTP_NO_HEADER_INDEX) == 0) {
    return std::unexpected(Error::Win32(LastCode(), L"WinHttpQueryHeaders"));
  }
  return status;
}

// The Content-Length the server states; 0 when it states none.
[[nodiscard]] std::uint64_t StatedLength(HINTERNET request) noexcept {
  std::uint64_t length = 0;
  DWORD size = sizeof(length);
  if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER64,
                          WINHTTP_HEADER_NAME_BY_INDEX, &length, &size,
                          WINHTTP_NO_HEADER_INDEX) == 0) {
    return 0;
  }
  return length;
}

[[nodiscard]] Result<HttpsStatus> ReadBody(Request& request, const HttpsLimits& limits,
                                           const std::stop_token& stop, const HttpsBodySink& sink) {
  const auto too_large = [&limits] {
    return Error::Win32(ERROR_FILE_TOO_LARGE,
                        std::format(L"download larger than {} bytes", limits.max_size));
  };
  if (StatedLength(request.get()) > limits.max_size) {
    return std::unexpected(too_large());
  }
  std::vector<std::byte>& part = request.exchange().part;
  std::uint64_t total = 0;
  for (;;) {
    const Result<DWORD> read = Run(request, stop, L"WinHttpReadData", [&] {
      // In asynchronous mode the count comes with the callback: null here.
      return WinHttpReadData(request.get(), part.data(), static_cast<DWORD>(part.size()), nullptr);
    });
    if (!read) {
      return std::unexpected(read.error());
    }
    if (*read == 0) {
      return HttpsStatus::kOk;
    }
    total += *read;
    if (total > limits.max_size) {
      return std::unexpected(too_large());
    }
    if (Result<void> taken = sink(std::span(part).first(*read)); !taken) {
      return std::unexpected(taken.error());
    }
  }
}

}  // namespace

Result<HttpsStatus> HttpsGet(const HttpsRequest& request, const std::stop_token& stop,
                             const HttpsBodySink& sink) {
  URL_COMPONENTS parts{};
  parts.dwStructSize = sizeof(parts);
  parts.dwHostNameLength = static_cast<DWORD>(-1);
  parts.dwUrlPathLength = static_cast<DWORD>(-1);
  parts.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (WinHttpCrackUrl(request.url.c_str(), static_cast<DWORD>(request.url.size()), 0, &parts) ==
          0 ||
      parts.nScheme != INTERNET_SCHEME_HTTPS || parts.lpszHostName == nullptr) {
    return std::unexpected(Error::Win32(ERROR_INVALID_PARAMETER, L"not an https:// URL"));
  }
  const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  std::wstring path(parts.lpszUrlPath != nullptr ? parts.lpszUrlPath : L"",
                    parts.lpszUrlPath != nullptr ? parts.dwUrlPathLength : 0);
  if (parts.lpszExtraInfo != nullptr) {
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
  }
  if (stop.stop_requested()) {
    return std::unexpected(Cancelled());
  }

  const unique_winhttp session(
      WinHttpOpen(request.user_agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
  if (!session) {
    return std::unexpected(Error::Win32(LastCode(), L"WinHttpOpen"));
  }
  const int connect = Milliseconds(request.limits.connect_time);
  const int receive = Milliseconds(request.limits.receive_time);
  if (WinHttpSetTimeouts(session.get(), connect, connect, receive, receive) == 0) {
    return std::unexpected(Error::Win32(LastCode(), L"WinHttpSetTimeouts"));
  }
  if (const Result<void> set =
          SetOption(session.get(), WINHTTP_OPTION_REDIRECT_POLICY,
                    WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP, L"redirect policy")
              .and_then([&] {
                return SetOption(session.get(), WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS,
                                 request.limits.max_redirects, L"redirect limit");
              });
      !set) {
    return std::unexpected(set.error());
  }
  const unique_winhttp connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
  if (!connection) {
    return std::unexpected(Error::Win32(LastCode(), L"WinHttpConnect"));
  }
  // Declared after the session and the connection: closed and waited for before them.
  Request get;
  if (const Result<void> opened =
          get.Open(connection.get(), path)
              .and_then([&] {
                return SetOption(get.get(), WINHTTP_OPTION_AUTOLOGON_POLICY,
                                 WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH, L"logon policy");
              })
              .and_then([&] {
                return SetOption(get.get(), WINHTTP_OPTION_DISABLE_FEATURE,
                                 WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION,
                                 L"cookies and authentication");
              });
      !opened) {
    return std::unexpected(opened.error());
  }
  const auto context = std::bit_cast<DWORD_PTR>(&get.exchange());
  const Result<DWORD> answered =
      Run(get, stop, L"WinHttpSendRequest", [&] {
        return WinHttpSendRequest(get.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                  WINHTTP_NO_REQUEST_DATA, 0, 0, context);
      }).and_then([&](DWORD /*none*/) {
        return Run(get, stop, L"WinHttpReceiveResponse",
                   [&] { return WinHttpReceiveResponse(get.get(), nullptr); });
      });
  if (!answered) {
    return std::unexpected(answered.error());
  }
  const Result<DWORD> status = StatusOf(get.get());
  if (!status) {
    return std::unexpected(status.error());
  }
  switch (*status) {
    case kStatusOk:
      return ReadBody(get, request.limits, stop, sink);
    case kStatusNotFound:
      return HttpsStatus::kNotFound;
    case kStatusUnauthorized:
    case kStatusProxyAuthentication:
      return std::unexpected(
          Error::Win32(ERROR_ACCESS_DENIED,
                       std::format(L"HTTP {}, credentials asked for; none are sent", *status)));
    default:
      return std::unexpected(Error::Win32(
          ERROR_BAD_NET_RESP, std::format(L"HTTP {}{}", *status,
                                          *status >= kRedirectsFrom && *status <= kRedirectsTo
                                              ? L", a redirect not followed"
                                              : L"")));
  }
}

}  // namespace qi::native
