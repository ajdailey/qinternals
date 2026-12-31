#include "qi/enrich/address_names.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/common/utf16.h"
#include "qi/common/visible_text.h"
#include "qi/native/character_kind.h"
#include "qi/workers/operation.h"

namespace qi::enrich {
namespace {

using snapshot::IpAddress;

// One Resolve's answers, written by the lookup threads.
struct Wait {
  std::mutex mutex;  // Guards answers.
  std::condition_variable_any answered;
  std::map<IpAddress, AddressName> answers;
};

// A lookup queued or running, and the Resolve calls that wait for it.
struct Entry {
  std::vector<std::shared_ptr<Wait>> waits{};
  bool running = false;
  bool abandoned = false;  // A Resolve gave up on it while it ran.
};

[[nodiscard]] native::IpEndpoint EndpointOf(const IpAddress& address) {
  return {.ipv6 = address.ipv6, .address = address.bytes, .scope_id = address.scope_id, .port = 0};
}

[[nodiscard]] constexpr bool IsDigit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }

[[nodiscard]] constexpr bool IsHexLetter(wchar_t c) noexcept {
  return (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
}

[[nodiscard]] constexpr bool IsLetter(wchar_t c) noexcept {
  return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

// Decimal, or hexadecimal after 0x.
[[nodiscard]] bool IsNumber(std::wstring_view label) noexcept {
  if (label.starts_with(L"0x") || label.starts_with(L"0X")) {
    return std::ranges::all_of(label.substr(2),
                               [](wchar_t c) { return IsDigit(c) || IsHexLetter(c); });
  }
  return std::ranges::all_of(label, IsDigit);
}

}  // namespace

bool IsHostName(std::wstring_view name) noexcept {
  constexpr std::size_t kMostCharacters = 253;
  constexpr std::wstring_view kPunctuation = L"-_.";
  if (name.ends_with(L'.')) {
    name.remove_suffix(1);  // The root of a full name.
  }
  const std::size_t dot = name.rfind(L'.');
  const std::wstring_view last = dot == std::wstring_view::npos ? name : name.substr(dot + 1);
  return !last.empty() && name.size() <= kMostCharacters && !IsNumber(last) &&
         std::ranges::all_of(name, [kPunctuation](wchar_t c) {
           return IsLetter(c) || IsDigit(c) || kPunctuation.contains(c);
         });
}

bool IsOwnNetworkName(std::wstring_view name) {
  constexpr std::size_t kMostUnits = 254;  // With the root's dot.
  constexpr char32_t kFirstOther = 0x80;
  constexpr wchar_t kAnyLetter = L'm';  // No hexadecimal digit.
  if (name.size() > kMostUnits || VisibleText(std::wstring(name)) != name) {
    return false;
  }
  std::wstring ascii;  // `name` with an ASCII letter or digit for each other one, without marks.
  for (std::span<const wchar_t> rest(name); !rest.empty();) {
    const Utf16Character next = FirstCharacter(rest);
    rest = rest.subspan(next.units);
    if (next.value < kFirstOther) {
      ascii.push_back(static_cast<wchar_t>(next.value));
      continue;
    }
    const native::CharacterFacts facts = native::FactsOf(next.value);
    switch (facts.kind) {
      case native::CharacterKind::kLetter:
        ascii.push_back(kAnyLetter);
        break;
      case native::CharacterKind::kDigit:
        ascii.push_back(static_cast<wchar_t>(L'0' + facts.digit));
        break;
      case native::CharacterKind::kMark:
        break;
      case native::CharacterKind::kOther:
        return false;
    }
  }
  return IsHostName(ascii);
}

OwnNetworkLookup::OwnNetworkLookup() : winsock_(native::Winsock::Start()) {}

Result<std::wstring> OwnNetworkLookup::HostName(const IpAddress& address,
                                                const std::stop_token& /*stop*/) {
  if (!winsock_) {
    return std::unexpected(winsock_.error());
  }
  return native::LookUpHostName(EndpointOf(address));
}

Result<std::wstring> DnsLookup::HostName(const IpAddress& address, const std::stop_token& stop) {
  return native::QueryDnsHostName(EndpointOf(address), kDnsQueryBound, stop);
}

NameLookupByNetwork::NameLookupByNetwork(std::unique_ptr<NameLookup> own_network,
                                         std::unique_ptr<NameLookup> other)
    : own_network_(std::move(own_network)), other_(std::move(other)) {}

Result<std::wstring> NameLookupByNetwork::HostName(const IpAddress& address,
                                                   const std::stop_token& stop) {
  return (snapshot::IsOwnNetwork(address) ? own_network_ : other_)->HostName(address, stop);
}

std::shared_ptr<NameLookup> SystemNameLookups() {
  return std::make_shared<NameLookupByNetwork>(std::make_unique<OwnNetworkLookup>(),
                                               std::make_unique<DnsLookup>());
}

// What the threads share. Lock order: mutex_, then a Wait's mutex. Neither is held across a lookup.
class AddressNames::State {
 public:
  explicit State(std::shared_ptr<NameLookup> lookup) : lookup_(std::move(lookup)) {}

  struct Added {
    AddressAnswers known;              // Answered without a lookup.
    std::vector<IpAddress> pending;    // Queued or joined for the wait.
    std::vector<std::size_t> threads;  // The numbers of the threads to start.

    [[nodiscard]] bool Has(const IpAddress& address) const {
      return std::ranges::find(known, address, &AddressAnswers::value_type::first) != known.end() ||
             std::ranges::find(pending, address) != pending.end();
    }
  };

  [[nodiscard]] Added Add(std::span<const IpAddress> addresses, const std::shared_ptr<Wait>& wait) {
    Added added;
    {
      const std::scoped_lock lock(mutex_);
      for (const IpAddress& address : addresses) {
        if (added.Has(address)) {
          continue;
        }
        if (!snapshot::IsLookedUp(address)) {
          added.known.emplace_back(address, AddressName{.outcome = NameOutcome::kNotLookedUp});
          continue;
        }
        if (const auto kept = cache_.find(address); kept != cache_.end()) {
          added.known.emplace_back(address, kept->second);
          continue;
        }
        auto entry = entries_.find(address);
        if (closed_ || (entry != entries_.end() && entry->second.abandoned)) {
          added.known.emplace_back(address, AddressName{.outcome = NameOutcome::kAbandoned});
          continue;
        }
        if (entry == entries_.end()) {
          entry = entries_.emplace(address, Entry{}).first;
          queue_.push_back(address);
        }
        entry->second.waits.push_back(wait);
        added.pending.push_back(address);
      }
      for (std::size_t ready = idle_; queue_.size() > ready && threads_ < kMostLookups; ++ready) {
        added.threads.push_back(++threads_);
      }
    }
    queued_.notify_all();
    return added;
  }

  // After a thread did not start, or its loop threw.
  // Lowers the thread count by `count` threads that ended or never started.
  void LowerThreads(std::size_t count) {
    const std::scoped_lock lock(mutex_);
    threads_ -= count;
  }

  // Answers each of `pending` that `wait` has no answer for with kAbandoned: its lookup is dropped
  // when queued for nobody else, and marked abandoned when it runs.
  void GiveUp(const std::shared_ptr<Wait>& wait, std::span<const IpAddress> pending) {
    const std::scoped_lock lock(mutex_, wait->mutex);
    for (const IpAddress& address : pending) {
      if (!wait->answers.emplace(address, AddressName{.outcome = NameOutcome::kAbandoned}).second) {
        continue;
      }
      const auto entry = entries_.find(address);
      if (entry == entries_.end()) {
        continue;
      }
      std::erase(entry->second.waits, wait);
      if (entry->second.running) {
        entry->second.abandoned = true;
      } else if (entry->second.waits.empty()) {
        std::erase(queue_, address);
        entries_.erase(entry);
      }
    }
  }

  // From here no lookup starts and every queued one is dropped. A Resolve that waits for one ends
  // at its bound or its stop.
  void Close() {
    {
      const std::scoped_lock lock(mutex_);
      closed_ = true;
      for (const IpAddress& address : queue_) {
        entries_.erase(address);
      }
      queue_.clear();
    }
    queued_.notify_all();
  }

  // The loop of one thread. A lookup that throws is a failed one: its waiters still get an answer.
  // Anything else that throws (out of memory) ends the thread, which leaves the count first, so
  // another can start.
  void Run(const std::stop_token& stop) {
    try {
      while (const std::optional<IpAddress> address = Next(stop)) {
        AddressName answer{.outcome = NameOutcome::kNoName};
        try {
          const Result<std::wstring> name = lookup_->HostName(*address, stop);
          if (name &&
              (snapshot::IsOwnNetwork(*address) ? IsOwnNetworkName(*name) : IsHostName(*name))) {
            answer = AddressName{.outcome = NameOutcome::kNamed, .name = *name};
          }
        } catch (...) {
          answer = AddressName{.outcome = NameOutcome::kNoName};
        }
        Finish(*address, answer);
      }
    } catch (...) {
      LowerThreads(1);
      throw;
    }
  }

 private:
  // Waits for a queued lookup and marks it running; nullopt once closed or stopped.
  [[nodiscard]] std::optional<IpAddress> Next(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    ++idle_;
    const bool woken = queued_.wait(lock, stop, [this] { return closed_ || !queue_.empty(); });
    --idle_;
    if (!woken || closed_) {
      --threads_;
      return std::nullopt;
    }
    const IpAddress address = queue_.front();
    queue_.pop_front();
    entries_.at(address).running = true;
    return address;
  }

  // Keeps the answer and gives it to every Resolve that waits for it.
  void Finish(const IpAddress& address, const AddressName& answer) {
    std::vector<std::shared_ptr<Wait>> waits;
    {
      const std::scoped_lock lock(mutex_);
      if (!cache_.contains(address)) {
        if (cache_.size() >= kMostCachedAddresses) {
          cache_.erase(kept_order_.front());
          kept_order_.pop_front();
        }
        kept_order_.push_back(address);
      }
      cache_.insert_or_assign(address, answer);
      const auto entry = entries_.find(address);
      if (entry != entries_.end()) {
        waits = std::move(entry->second.waits);
        entries_.erase(entry);
      }
      for (const std::shared_ptr<Wait>& wait : waits) {
        const std::scoped_lock answers(wait->mutex);
        wait->answers.insert_or_assign(address, answer);
      }
    }
    for (const std::shared_ptr<Wait>& wait : waits) {
      wait->answered.notify_all();
    }
  }

  const std::shared_ptr<NameLookup> lookup_;
  std::mutex mutex_;  // Guards the members below.
  std::condition_variable_any queued_;
  std::map<IpAddress, Entry> entries_;
  std::deque<IpAddress> queue_;  // Queued lookups, in order; each has an entry.
  std::map<IpAddress, AddressName> cache_;
  std::deque<IpAddress> kept_order_;  // The cache's addresses, first kept first.
  std::size_t threads_ = 0;
  std::size_t idle_ = 0;
  bool closed_ = false;
};

AddressNames::AddressNames(workers::Workers& workers, std::shared_ptr<NameLookup> lookup,
                           std::chrono::milliseconds wait_bound)
    : workers_(&workers),
      wait_bound_(wait_bound),
      state_(std::make_shared<State>(std::move(lookup))) {
  workers.AddShutdownStep(workers::Phase::kCancel, L"address names",
                          [state = state_] { state->Close(); });
}

AddressNames::~AddressNames() { state_->Close(); }

AddressAnswers AddressNames::Resolve(std::span<const snapshot::IpAddress> addresses,
                                     const std::stop_token& stop) {
  const auto wait = std::make_shared<Wait>();
  const State::Added added = state_->Add(addresses, wait);
  for (std::size_t i = 0; i < added.threads.size(); ++i) {
    try {
      const workers::OperationHandle thread = workers_->DedicatedAbandonable(
          std::format(L"dns-{}", added.threads.at(i)),
          [state = state_](const std::stop_token& token) { state->Run(token); });
      if (thread.status() == workers::OperationStatus::kRefused) {
        state_->LowerThreads(1);  // The shutdown has begun.
      }
    } catch (...) {
      state_->LowerThreads(added.threads.size() - i);  // This one and every one after it.
      state_->GiveUp(wait, added.pending);
      throw;
    }
  }
  if (!added.pending.empty()) {
    const auto deadline = std::chrono::steady_clock::now() + wait_bound_;
    std::unique_lock lock(wait->mutex);
    static_cast<void>(wait->answered.wait_until(lock, stop, deadline, [&wait, &added] {
      return std::ranges::all_of(added.pending, [&wait](const IpAddress& address) {
        return wait->answers.contains(address);
      });
    }));
  }
  state_->GiveUp(wait, added.pending);
  AddressAnswers answers;
  std::set<IpAddress> seen;
  const std::scoped_lock lock(wait->mutex);
  for (const IpAddress& address : addresses) {
    if (!seen.insert(address).second) {
      continue;
    }
    const auto known = std::ranges::find(added.known, address, &AddressAnswers::value_type::first);
    if (known != added.known.end()) {
      answers.emplace_back(address, known->second);
    } else if (const auto answer = wait->answers.find(address); answer != wait->answers.end()) {
      answers.emplace_back(address, answer->second);
    }
  }
  return answers;
}

}  // namespace qi::enrich
