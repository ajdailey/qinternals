#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/enrich/address_name.h"
#include "qi/native/endpoints.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/workers/workers.h"

namespace qi::enrich {

// How long Resolve waits for an address's name before it answers kAbandoned. The one place the
// bound is set.
inline constexpr std::chrono::seconds kNameWaitBound{5};

// How long one DNS query runs before it is canceled. Longer than kNameWaitBound, so an answer that
// comes after the wait is still kept.
inline constexpr std::chrono::seconds kDnsQueryBound{15};

// Whether `name`, an answer to a reverse lookup, can be a host name: letters, digits, '-', '_' and
// '.', at most 253 characters, and a last label that is no number, as an address in any notation
// has (192.0.2.1, 0x7F000001). Its author is the owner of the address's reverse zone.
[[nodiscard]] bool IsHostName(std::wstring_view name) noexcept;

// IsHostName, with the letters and digits of any language: for a computer of the own network, whose
// owner can name it in any. Digits of any language make a number, and a name with a hidden
// character (VisibleText) is refused.
[[nodiscard]] bool IsOwnNetworkName(std::wstring_view name);

// Looks up the host name of an address. Blocks; `stop`, requested at the shutdown, ends a lookup
// that can be canceled. Called from several threads at once, one of which the shutdown can leave
// blocked in a call: an implementation holds nothing that must outlive it by another owner.
class NameLookup {
 public:
  NameLookup() = default;
  NameLookup(const NameLookup&) = delete;
  NameLookup& operator=(const NameLookup&) = delete;
  NameLookup(NameLookup&&) = delete;
  NameLookup& operator=(NameLookup&&) = delete;
  virtual ~NameLookup() = default;

  [[nodiscard]] virtual Result<std::wstring> HostName(const snapshot::IpAddress& address,
                                                      const std::stop_token& stop) = 0;
};

// For an address of the own network: native::LookUpHostName, which can ask the address itself and
// cannot be canceled. Winsock is started for the object's life; when it does not start, every
// lookup fails with its error.
class OwnNetworkLookup final : public NameLookup {
 public:
  OwnNetworkLookup();
  [[nodiscard]] Result<std::wstring> HostName(const snapshot::IpAddress& address,
                                              const std::stop_token& stop) override;

 private:
  Result<native::Winsock> winsock_;
};

// For a public address: native::QueryDnsHostName, canceled after kDnsQueryBound.
class DnsLookup final : public NameLookup {
 public:
  [[nodiscard]] Result<std::wstring> HostName(const snapshot::IpAddress& address,
                                              const std::stop_token& stop) override;
};

// `own_network` for each address of snapshot::IsOwnNetwork, `other` for every other one.
class NameLookupByNetwork final : public NameLookup {
 public:
  NameLookupByNetwork(std::unique_ptr<NameLookup> own_network, std::unique_ptr<NameLookup> other);
  [[nodiscard]] Result<std::wstring> HostName(const snapshot::IpAddress& address,
                                              const std::stop_token& stop) override;

 private:
  std::unique_ptr<NameLookup> own_network_;
  std::unique_ptr<NameLookup> other_;
};

// The lookups of the programs: OwnNetworkLookup and DnsLookup by network.
[[nodiscard]] std::shared_ptr<NameLookup> SystemNameLookups();

using AddressAnswers = std::vector<std::pair<snapshot::IpAddress, AddressName>>;

// The host names of addresses, for any thread. Answers are kept in memory for the life of the
// object, for at most kMostCachedAddresses addresses (the first kept makes room); a lookup that
// fails is kept too, as kNoName, and so is an answer that IsHostName refuses,
// or IsOwnNetworkName for an address of the own network.
//
// A lookup runs on one of the `qi-dns-<n>` threads (Workers::DedicatedAbandonable), at most
// kMostLookups at once: GetNameInfoW cannot be canceled, and a DNS server that does not answer
// holds it past the shutdown's join bound. Shutdown step 2 drops every queued lookup; when the
// abandonable threads are stopped a DNS query is canceled, and a GetNameInfoW still running is left
// behind.
class AddressNames {
 public:
  static constexpr std::size_t kMostLookups = 4;
  static constexpr std::size_t kMostCachedAddresses = 8192;

  AddressNames(workers::Workers& workers, std::shared_ptr<NameLookup> lookup,
               std::chrono::milliseconds wait_bound = kNameWaitBound);
  AddressNames(const AddressNames&) = delete;
  AddressNames& operator=(const AddressNames&) = delete;
  AddressNames(AddressNames&&) = delete;
  AddressNames& operator=(AddressNames&&) = delete;
  // Drops every queued lookup. Comes before the end of `workers`.
  ~AddressNames();

  // The answer for each distinct address, in their first order. A kept answer comes at once;
  // an unspecified or loopback address is kNotLookedUp; an address whose lookup an earlier call
  // abandoned and which still runs is kAbandoned at once. Every other address is queued, or joins
  // its queued or running lookup, and the call waits until each has its answer or the wait bound
  // passes: the rest are then kAbandoned, their queued lookups dropped, and a running lookup's
  // answer is kept when it comes. `stop` ends the wait the same way. Blocks: call it on a worker.
  // Throws when no lookup thread runs and none can start.
  [[nodiscard]] AddressAnswers Resolve(std::span<const snapshot::IpAddress> addresses,
                                       const std::stop_token& stop);

 private:
  class State;

  workers::Workers* workers_;
  std::chrono::milliseconds wait_bound_;
  std::shared_ptr<State> state_;  // Shared with the threads, which can outlive this object.
};

}  // namespace qi::enrich
