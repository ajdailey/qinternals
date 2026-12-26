// QueryDnsHostName of endpoints.h: one asynchronous DnsQueryEx, waited for and canceled here.

#include <windows.h>
// windns.h needs windows.h first.
#include <windns.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <type_traits>

#include "qi/native/endpoints.h"
#include "qi/native/threads.h"
#include "reverse_name.h"

namespace qi::native {
namespace {

// DNS and the hosts file only: no NetBIOS, no multicast (LLMNR, mDNS), and the name as it is, with
// no suffix of this computer added. DNS_QUERY_DISABLE_IDN_ENCODING treats an xn-- name as the ASCII
// text it is.
constexpr ULONG64 kDnsOnly = DNS_QUERY_NO_NETBT | DNS_QUERY_NO_MULTICAST | DNS_QUERY_TREAT_AS_FQDN |
                             DNS_QUERY_DISABLE_IDN_ENCODING;

struct FreeRecords {
  void operator()(DNS_RECORDW* records) const noexcept { DnsFree(records, DnsFreeRecordList); }
};
using RecordList = std::unique_ptr<DNS_RECORDW, FreeRecords>;

void WINAPI SetCompleted(void* context, DNS_QUERY_RESULT* /*results*/) {
  static_cast<const KernelEvent*>(context)->Set();
}

[[nodiscard]] std::unexpected<Error> Failed(DWORD code) {
  return std::unexpected(Error::Win32(code, L"DnsQueryEx"));
}

// The name in the first PTR record of `records`; empty without one.
[[nodiscard]] std::wstring FirstHostName(const DNS_RECORDW* records) {
  for (const DNS_RECORDW* record = records; record != nullptr; record = record->pNext) {
    if (record->wType != DNS_TYPE_PTR) {
      continue;  // A CNAME of a delegated reverse zone.
    }
    // Data is a union, whose PTR member starts with the name's pointer: read as bytes.
    const wchar_t* name = nullptr;
    static_assert(offsetof(DNS_PTR_DATAW, pNameHost) == 0);
    std::memcpy(static_cast<void*>(&name),
                std::as_bytes(std::span(record, 1)).subspan(offsetof(DNS_RECORDW, Data)).data(),
                sizeof(name));
    if (name != nullptr) {
      return name;
    }
  }
  return {};
}

}  // namespace

Result<std::wstring> QueryDnsHostName(const IpEndpoint& address, std::chrono::milliseconds bound,
                                      const std::stop_token& stop) {
  if (stop.stop_requested()) {
    return Failed(ERROR_CANCELLED);
  }
  Result<KernelEvent> completed = KernelEvent::Create();
  if (!completed) {
    return std::unexpected(completed.error());
  }
  const Result<KernelEvent> stopped = KernelEvent::Create();
  if (!stopped) {
    return std::unexpected(stopped.error());
  }
  const std::wstring name = ReverseName(address);
  DNS_QUERY_REQUEST request{};
  request.Version = DNS_QUERY_REQUEST_VERSION1;
  request.QueryName = name.c_str();
  request.QueryType = DNS_TYPE_PTR;
  request.QueryOptions = kDnsOnly;
  request.pQueryCompletionCallback = &SetCompleted;
  request.pQueryContext = &*completed;
  DNS_QUERY_RESULT results{};
  results.Version = DNS_QUERY_RESULTS_VERSION1;
  DNS_QUERY_CANCEL cancel{};

  DNS_STATUS status = DnsQueryEx(&request, &results, &cancel);
  std::optional<DWORD> given_up;
  if (status == DNS_REQUEST_PENDING) {
    const std::stop_callback on_stop(stop, [&stopped]() noexcept { stopped->Set(); });
    const std::optional<int> ended = KernelEvent::WaitForEither(*completed, *stopped, bound);
    if (ended != 0) {
      given_up = ended ? ERROR_CANCELLED : WAIT_TIMEOUT;
      DnsCancelQuery(&cancel);
      // The query writes to this frame until its callback has run, which a cancel brings on.
      static_cast<void>(completed->WaitFor(std::nullopt));
    }
    status = results.QueryStatus;
  }
  static_assert(std::is_same_v<decltype(results.pQueryRecords), DNS_RECORDW*>);
  const RecordList records(results.pQueryRecords);
  if (status != ERROR_SUCCESS) {
    return Failed(given_up.value_or(static_cast<DWORD>(status)));
  }
  std::wstring host = FirstHostName(records.get());
  if (host.empty()) {
    return Failed(DNS_INFO_NO_RECORDS);
  }
  return host;
}

}  // namespace qi::native
