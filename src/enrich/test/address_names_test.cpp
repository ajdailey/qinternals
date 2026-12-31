// AddressNames over a fake lookup that a test can hold, as a DNS server that does not answer: the
// cache, the lookup limit, the wait bound, dropped lookups and the shutdown. No test uses the
// network.

#include "qi/enrich/address_names.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "qi/common/error.h"
#include "qi/enrich/address_name.h"
#include "qi/snapshot/endpoint_snapshot.h"
#include "qi/test_support/qi_threads.h"
#include "qi/test_support/recording_log_sink.h"
#include "qi/workers/operation.h"
#include "qi/workers/workers.h"

namespace qi::enrich {
namespace {

using snapshot::IpAddress;

constexpr std::chrono::milliseconds kBound{30000};
constexpr std::chrono::milliseconds kShortWait{200};
constexpr std::chrono::milliseconds kSettle{50};
constexpr std::uint32_t kHostNotFound = 11001;
constexpr std::uint8_t kTestNet = 192;  // 192.0.2.<n>, TEST-NET-1.
constexpr std::uint8_t kNoNameHost = 99;
constexpr std::size_t kManyAddresses = 10;
constexpr int kMostLookups = static_cast<int>(AddressNames::kMostLookups);
constexpr std::uint8_t kDroppedHost = 50;
constexpr std::uint8_t kOtherDroppedHost = 51;
constexpr std::uint8_t kLaterHost = 52;

[[nodiscard]] bool WaitUntil(const std::function<bool()>& done) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return done();
    }
    std::this_thread::yield();
  }
  return true;
}

[[nodiscard]] IpAddress TestNet(std::uint8_t host) {
  IpAddress address;
  address.bytes.at(0) = kTestNet;
  address.bytes.at(2) = 2;
  address.bytes.at(3) = host;
  return address;
}

[[nodiscard]] std::wstring NameOf(const IpAddress& address) {
  return std::format(L"host-{}.test", address.bytes.at(3));
}

// Names 192.0.2.<n> host-<n>.test, but 192.0.2.99, which has no name. Closed, every lookup waits
// until Open, or OpenFor its address. Records the addresses looked up, in order.
class FakeLookup final : public NameLookup {
 public:
  explicit FakeLookup(bool open = true) : open_(open) {}

  [[nodiscard]] Result<std::wstring> HostName(const IpAddress& address,
                                              const std::stop_token& /*stop*/) override {
    std::unique_lock lock(mutex_);
    ++calls_;
    ++running_;
    most_ = std::max(most_, running_);
    asked_.push_back(address);
    gate_.wait(lock, [this, &address] {
      return open_ || std::ranges::find(opened_, address) != opened_.end();
    });
    --running_;
    if (address.bytes.at(3) == kNoNameHost) {
      return std::unexpected(Error::Win32(kHostNotFound, L"mock lookup"));
    }
    return NameOf(address);
  }

  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      open_ = true;
    }
    gate_.notify_all();
  }
  void OpenFor(const IpAddress& address) {
    {
      const std::scoped_lock lock(mutex_);
      opened_.push_back(address);
    }
    gate_.notify_all();
  }
  [[nodiscard]] std::vector<IpAddress> asked() {
    const std::scoped_lock lock(mutex_);
    return asked_;
  }
  [[nodiscard]] int calls() {
    const std::scoped_lock lock(mutex_);
    return calls_;
  }
  [[nodiscard]] int running() {
    const std::scoped_lock lock(mutex_);
    return running_;
  }
  [[nodiscard]] int most() {
    const std::scoped_lock lock(mutex_);
    return most_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable gate_;
  bool open_;
  std::vector<IpAddress> opened_;
  std::vector<IpAddress> asked_;
  int calls_ = 0;
  int running_ = 0;
  int most_ = 0;
};

// One Resolve run on the I/O pool, its answers read by the test thread.
class Pending {
 public:
  [[nodiscard]] workers::OperationHandle Start(workers::Workers& workers, AddressNames& names,
                                               std::vector<IpAddress> addresses) {
    return workers.Submit(
        workers::Pool::kIo, L"mock resolve",
        [this, &names, input = std::move(addresses)](const std::stop_token& stop) {
          AddressAnswers answers = names.Resolve(input, stop);
          const std::scoped_lock lock(mutex_);
          answers_ = std::move(answers);
        });
  }
  [[nodiscard]] std::optional<AddressAnswers> Wait() {
    static_cast<void>(WaitUntil([this] {
      const std::scoped_lock lock(mutex_);
      return answers_.has_value();
    }));
    const std::scoped_lock lock(mutex_);
    return answers_;
  }

 private:
  std::mutex mutex_;
  std::optional<AddressAnswers> answers_;
};

[[nodiscard]] AddressName Named(const IpAddress& address) {
  return {.outcome = NameOutcome::kNamed, .name = NameOf(address)};
}

TEST(HostNameTest, AnAddressAndOtherCharactersAreNoHostName) {
  for (const std::wstring_view name :
       {L"mock.test", L"host-7.mock.test.", L"_mock._tcp.test", L"MOCKPC", L"7.mock.test",
        L"192.0.2.1.test", L"xn--mock-abc.test"}) {
    EXPECT_TRUE(IsHostName(name)) << std::wstring(name);
  }
  for (const std::wstring_view name :
       {L"", L".", L"192.0.2.1", L"192.0.2.1.", L"192.0.2", L"3221225985", L"0xC0000201",
        L"mock.0x1", L"2001:db8::1", L"[2001:db8::1]", L"mock test", L"mock.test:443",
        L"mock.test (x)", L"mock\x202E.test", L"m\x00FC.test"}) {
    EXPECT_FALSE(IsHostName(name)) << std::wstring(name);
  }
  EXPECT_TRUE(IsHostName(std::wstring(253, L'm')));
  EXPECT_FALSE(IsHostName(std::wstring(254, L'm')));
}

TEST(HostNameTest, AnOwnNetworkNameHasLettersOfAnyLanguage) {
  // Latin, combining accent, Greek, Hindi, Thai, Japanese, Chinese past U+FFFF, Arabic digits.
  for (const std::wstring_view name :
       {L"MOCK-PC", L"mock.test.", L"MOCK-\u00DC", L"MOCK-U\u0308.test", L"\u03A9mega",
        L"\u0928\u093E\u092E", L"\u0E01\u0E31\u0E1A", L"\u30B5\u30FC\u30D0", L"\U00020000-1",
        L"mock\u0661"}) {
    EXPECT_TRUE(IsOwnNetworkName(name)) << std::wstring(name);
  }
  // An address in ASCII, Arabic and full-width digits, and with an accent; characters that are
  // neither letter nor digit; a direction mark; an accent alone.
  for (const std::wstring_view name :
       {L"", L"192.0.2.1", L"\u0661\u0669\u0662.\u0660.\u0662.\u0661", L"192.0.2.\uFF11",
        L"192.0.2.1\u0308", L"192.0.2.1\uFF0Em", L"mock test", L"mock\u3000test", L"mock\u202Etest",
        L"mock\u00FC (x)", L"\u0308"}) {
    EXPECT_FALSE(IsOwnNetworkName(name)) << std::wstring(name);
  }
}

// Answers every address with `name`.
class OneName final : public NameLookup {
 public:
  explicit OneName(std::wstring name) : name_(std::move(name)) {}
  [[nodiscard]] Result<std::wstring> HostName(const IpAddress& /*address*/,
                                              const std::stop_token& /*stop*/) override {
    return name_;
  }

 private:
  std::wstring name_;
};

TEST(AddressNamesTest, AnAnswerThatIsNoHostNameIsNoName) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  // The owner of the address's reverse zone answers with another address.
  AddressNames names(workers, std::make_shared<OneName>(L"192.0.2.1"));
  Pending pending;
  static_cast<void>(pending.Start(workers, names, {TestNet(kLaterHost)}));
  EXPECT_EQ(pending.Wait(),
            (AddressAnswers{{TestNet(kLaterHost), AddressName{.outcome = NameOutcome::kNoName}}}));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// A computer of the own network shows a name in its owner's language; the same answer from a public
// address's reverse zone is refused, where such a name is written xn--.
TEST(AddressNamesTest, OnlyTheOwnNetworkHasNamesOutsideAscii) {
  const std::wstring name = L"MOCK-\u00DC";
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  AddressNames names(workers, std::make_shared<OneName>(name));
  const IpAddress own{.ipv6 = false, .bytes = {192, 168, 0, 7}};
  Pending pending;
  static_cast<void>(pending.Start(workers, names, {own, TestNet(kLaterHost)}));
  const AddressAnswers answers = pending.Wait().value_or(AddressAnswers{});
  ASSERT_EQ(answers.size(), 2U);
  for (const auto& [address, answer] : answers) {
    EXPECT_EQ(answer, address == own ? (AddressName{.outcome = NameOutcome::kNamed, .name = name})
                                     : AddressName{.outcome = NameOutcome::kNoName});
  }
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(NameLookupByNetworkTest, OnlyAnOwnNetworkAddressGoesToTheLookupThatCanAskIt) {
  NameLookupByNetwork lookup(std::make_unique<OneName>(L"own.test"),
                             std::make_unique<OneName>(L"dns.test"));
  const auto name_of = [&lookup](const IpAddress& address) {
    return lookup.HostName(address, std::stop_token()).value_or(std::wstring());
  };
  EXPECT_EQ(name_of({.ipv6 = false, .bytes = {192, 168, 0, 7}}), L"own.test");
  EXPECT_EQ(name_of({.ipv6 = true, .bytes = {0xFE, 0x80}}), L"own.test");
  EXPECT_EQ(name_of(TestNet(1)), L"dns.test");
  EXPECT_EQ(name_of({.ipv6 = false, .bytes = {100, 64, 0, 1}}), L"dns.test");
  EXPECT_EQ(name_of({.ipv6 = true, .bytes = {0x20, 0x01, 0x0D, 0xB8}}), L"dns.test");
}

// Runs until its stop is requested.
class UntilStopped final : public NameLookup {
 public:
  [[nodiscard]] Result<std::wstring> HostName(const IpAddress& /*address*/,
                                              const std::stop_token& stop) override {
    running_ = true;
    static_cast<void>(WaitUntil([&stop] { return stop.stop_requested(); }));
    return std::unexpected(Error::Win32(kHostNotFound, L"mock lookup"));
  }
  [[nodiscard]] bool running() const { return running_; }

 private:
  std::atomic<bool> running_ = false;
};

TEST(AddressNamesTest, TheShutdownStopsALookupThatCanBeCanceled) {
  test_support::RecordingLogSink log;
  const auto lookup = std::make_shared<UntilStopped>();
  {
    workers::Workers workers({}, log);
    AddressNames names(workers, lookup, kBound);
    Pending pending;
    static_cast<void>(pending.Start(workers, names, {TestNet(1)}));
    ASSERT_TRUE(WaitUntil([&lookup] { return lookup->running(); }));
    workers.Shutdown(workers::Trigger::kCtrlC);
  }
  EXPECT_EQ(log.Count(L"still running"), 0U);
}

TEST(AddressNamesTest, AnswersAreKeptForTheRun) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto lookup = std::make_shared<FakeLookup>();
  AddressNames names(workers, lookup);
  IpAddress loopback;
  loopback.bytes.at(0) = snapshot::detail::kLoopbackNet;
  loopback.bytes.at(3) = 1;
  const std::vector<IpAddress> asked{TestNet(1), TestNet(kNoNameHost), loopback, TestNet(1)};
  const AddressAnswers first = names.Resolve(asked, std::stop_token());
  EXPECT_EQ(first, (AddressAnswers{{TestNet(1), Named(TestNet(1))},
                                   {TestNet(kNoNameHost), {.outcome = NameOutcome::kNoName}},
                                   {loopback, {.outcome = NameOutcome::kNotLookedUp}}}));
  EXPECT_EQ(lookup->calls(), 2);
  EXPECT_EQ(names.Resolve(asked, std::stop_token()), first);
  EXPECT_EQ(lookup->calls(), 2);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

TEST(AddressNamesTest, AtMostFourLookupsRunAtOnce) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto lookup = std::make_shared<FakeLookup>(false);
  AddressNames names(workers, lookup, kBound);
  std::vector<IpAddress> asked;
  for (std::size_t i = 1; i <= kManyAddresses; ++i) {
    asked.push_back(TestNet(static_cast<std::uint8_t>(i)));
  }
  Pending pending;
  static_cast<void>(pending.Start(workers, names, asked));
  ASSERT_TRUE(WaitUntil([&lookup] { return lookup->running() == kMostLookups; }));
  std::this_thread::sleep_for(kSettle);
  EXPECT_EQ(lookup->running(), kMostLookups);
  lookup->Open();
  const AddressAnswers answers = pending.Wait().value_or(AddressAnswers{});
  ASSERT_EQ(answers.size(), kManyAddresses);
  EXPECT_TRUE(std::ranges::all_of(
      answers, [](const auto& answer) { return answer.second == Named(answer.first); }));
  EXPECT_EQ(lookup->most(), kMostLookups);
  EXPECT_EQ(lookup->calls(), static_cast<int>(kManyAddresses));
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// Past the bound the address is abandoned; a later call answers that at once while the lookup runs,
// and takes the kept answer once it comes.
TEST(AddressNamesTest, ALookupPastTheBoundIsAbandonedAndItsAnswerKept) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto lookup = std::make_shared<FakeLookup>(false);
  AddressNames names(workers, lookup, kShortWait);
  const std::vector<IpAddress> asked{TestNet(1)};
  const auto started = std::chrono::steady_clock::now();
  const AddressAnswers waited = names.Resolve(asked, std::stop_token());
  EXPECT_GE(std::chrono::steady_clock::now() - started, kShortWait);
  const AddressAnswers abandoned{{TestNet(1), {.outcome = NameOutcome::kAbandoned}}};
  EXPECT_EQ(waited, abandoned);
  const auto again = std::chrono::steady_clock::now();
  EXPECT_EQ(names.Resolve(asked, std::stop_token()), abandoned);
  EXPECT_LT(std::chrono::steady_clock::now() - again, kShortWait);
  lookup->Open();
  EXPECT_TRUE(WaitUntil([&names, &asked] {
    return names.Resolve(asked, std::stop_token()) ==
           AddressAnswers{{TestNet(1), Named(TestNet(1))}};
  }));
  EXPECT_EQ(lookup->calls(), 1);
  workers.Shutdown(workers::Trigger::kRunEnd);
}

// A canceled Resolve drops the lookups it queued that nobody else waits for: they never run. Three
// held lookups leave one thread, so the canceled Resolve's first address runs and its second stays
// queued; the cancel comes once the first runs, after its Resolve has queued both.
TEST(AddressNamesTest, ACanceledResolveDropsItsQueuedLookups) {
  test_support::RecordingLogSink log;
  workers::Workers workers({}, log);
  const auto lookup = std::make_shared<FakeLookup>(false);
  AddressNames names(workers, lookup, kBound);
  std::vector<IpAddress> held;
  for (int i = 1; i < kMostLookups; ++i) {
    held.push_back(TestNet(static_cast<std::uint8_t>(i)));
  }
  Pending holding;
  static_cast<void>(holding.Start(workers, names, held));
  ASSERT_TRUE(WaitUntil([&lookup] { return lookup->running() == kMostLookups - 1; }));
  Pending dropped;
  const workers::OperationHandle second =
      dropped.Start(workers, names, {TestNet(kDroppedHost), TestNet(kOtherDroppedHost)});
  ASSERT_TRUE(WaitUntil([&lookup] { return lookup->running() == kMostLookups; }));
  second.Cancel();
  const std::optional<AddressAnswers> waited = dropped.Wait();
  ASSERT_TRUE(waited.has_value());
  const AddressAnswers gone = waited.value_or(AddressAnswers{});
  EXPECT_EQ(gone.size(), 2U);
  EXPECT_TRUE(std::ranges::all_of(
      gone, [](const auto& answer) { return answer.second.outcome == NameOutcome::kAbandoned; }));
  // The freed thread takes the next queued lookup: a later address, not the dropped one.
  lookup->OpenFor(TestNet(kDroppedHost));
  Pending later;
  static_cast<void>(later.Start(workers, names, {TestNet(kLaterHost)}));
  ASSERT_TRUE(WaitUntil([&lookup] { return lookup->calls() == kMostLookups + 1; }));
  EXPECT_EQ(lookup->asked().back(), TestNet(kLaterHost));
  lookup->Open();
  ASSERT_TRUE(holding.Wait());
  ASSERT_TRUE(later.Wait());
  workers.Shutdown(workers::Trigger::kRunEnd);
  EXPECT_EQ(lookup->calls(), kMostLookups + 1);
}

// The shutdown ends inside the join bound with no WARN, so the exit code is unchanged: the blocked
// thread is left to end with the process.
TEST(AddressNamesTest, ABlockedLookupIsLeftBehindAtShutdown) {
  test_support::RecordingLogSink log;
  const auto lookup = std::make_shared<FakeLookup>(false);
  {
    workers::Workers workers({}, log);
    AddressNames names(workers, lookup, kBound);
    Pending pending;
    static_cast<void>(pending.Start(workers, names, {TestNet(1)}));
    ASSERT_TRUE(WaitUntil([&lookup] { return lookup->running() == 1; }));
    const auto started = std::chrono::steady_clock::now();
    workers.Shutdown(workers::Trigger::kCtrlC);
    EXPECT_LT(std::chrono::steady_clock::now() - started, workers::kDefaultJoinBound);
  }
  EXPECT_EQ(log.Count(L"INFO shutdown: qi-dns-1 still running"), 1U);
  EXPECT_EQ(log.Count(L"WARN"), 0U);
  EXPECT_EQ(test_support::QiThreadNames(), std::vector<std::wstring>{L"qi-dns-1"});
  lookup->Open();
  EXPECT_TRUE(test_support::QiThreadsAfter(kBound).empty());
}

}  // namespace
}  // namespace qi::enrich
