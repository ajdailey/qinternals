// The policy over the two symbol helpers, with fake ones: when a helper starts and ends, which file
// is blamed for a failure and refused, how many failures end the lookups, and the shutdown.

#include "helper_lookups.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <new>
#include <semaphore>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/native/devices.h"
#include "qi/native/performance_clock.h"
#include "qi/native/symbol_helper.h"
#include "qi/native/symbols.h"
#include "qi/test_support/scoped_temp_dir.h"
#include "symbol_engine_fixture.h"

namespace qi::enrich {
namespace {

using native::FoundSymbol;
using native::HelperEnd;
using native::HelperFailure;
using native::SymbolFailure;
using native::SymbolReply;
using Answer = std::expected<SymbolReply, HelperFailure>;

[[nodiscard]] Answer Named(const std::wstring& /*image*/) {
  return SymbolReply(FoundSymbol{.name = L"mock"});
}
[[nodiscard]] Answer Ended(HelperEnd end) {
  return std::unexpected(
      HelperFailure{.end = end, .error = Error::Win32(ERROR_PROCESS_ABORTED, L"mock helper")});
}

[[nodiscard]] std::function<Answer(const std::wstring&)> Ends(HelperEnd end) {
  return [end](const std::wstring& /*image*/) { return Ended(end); };
}

// What the fake helpers share with their test.
struct Script {
  std::atomic<int> started{0};
  std::atomic<int> alive{0};
  std::atomic<int> asked{0};
  std::atomic<bool> start_fails{false};
  std::function<Answer(const std::wstring& image)> answer = Named;
  std::counting_semaphore<> ended{0};
  std::chrono::milliseconds bound{};
  // The clock of LookupsByTheTestsClock, which only the test and a start move.
  std::atomic<native::AwakeTime> now{};
  native::AwakeTime start_takes{};

  void Pass(native::AwakeTime time) { now = now.load() + time; }
};

class FakeHelper final : public native::SymbolHelper {
 public:
  explicit FakeHelper(std::shared_ptr<Script> script) : script_(std::move(script)) {
    ++script_->alive;
  }
  FakeHelper(const FakeHelper&) = delete;
  FakeHelper& operator=(const FakeHelper&) = delete;
  FakeHelper(FakeHelper&&) = delete;
  FakeHelper& operator=(FakeHelper&&) = delete;
  ~FakeHelper() override {
    --script_->alive;
    script_->ended.release();
  }

  [[nodiscard]] Answer Ask(const native::SymbolLookup& lookup,
                           std::chrono::milliseconds bound) override {
    ++script_->asked;
    script_->bound = bound;
    return script_->answer(lookup.image->path());
  }
  void Stop() noexcept override {}

 private:
  std::shared_ptr<Script> script_;
};

class HelperLookupsTest : public ::testing::Test {
 protected:
  static constexpr std::size_t kFailures = 3;

  [[nodiscard]] std::shared_ptr<HelperLookups> Lookups(const HelperBounds& bounds = {},
                                                       HelperClock now = native::AwakeNow) {
    return HelperLookups::Make(
        [script = script_]() -> Result<std::unique_ptr<native::SymbolHelper>> {
          ++script->started;
          script->Pass(script->start_takes);
          if (script->start_fails) {
            return std::unexpected(Error::Win32(ERROR_ACCESS_DENIED, L"mock start"));
          }
          return std::make_unique<FakeHelper>(script);
        },
        workers_, log_, bounds, std::move(now));
  }
  [[nodiscard]] std::shared_ptr<HelperLookups> LookupsByTheTestsClock(
      const HelperBounds& bounds = {}) {
    return Lookups(bounds, [script = script_] { return script->now.load(); });
  }

  // A program image of its own identity.
  [[nodiscard]] SymbolQuery Image(const std::wstring& name) {
    const fs::path file = dir_.path() / name;
    if (!fs::exists(file)) {
      fs::copy_file(ProgramFolder() / native::kDbgHelpFile, file);
    }
    return {.image = file.wstring()};
  }

  // An image of the other group of files than Image's.
  [[nodiscard]] static SymbolQuery WindowsImage() {
    const fs::path windows = ValueOf(native::WindowsDirectory()).value_or(std::wstring());
    return {.image = (windows / L"System32" / L"ntdll.dll").wstring()};
  }

  [[nodiscard]] Script& script() { return *script_; }
  [[nodiscard]] test_support::RecordingLogSink& log() { return log_; }
  [[nodiscard]] workers::Workers& workers() { return workers_; }

 private:
  test_support::ScopedTempDir dir_;
  std::shared_ptr<Script> script_ = std::make_shared<Script>();
  test_support::RecordingLogSink log_;
  workers::Workers workers_{{}, log_};  // Last: its shutdown comes first.
};

TEST_F(HelperLookupsTest, OneHelperServesTheLookupsAndNoneStartsBefore) {
  const auto lookups = Lookups();
  EXPECT_EQ(script().started, 0);
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"b.dll"), {})));
  EXPECT_EQ(script().started, 1);
  EXPECT_EQ(script().asked, 2);
  EXPECT_LE(script().bound, std::chrono::milliseconds(kLookupBound));
  EXPECT_GT(script().bound, std::chrono::milliseconds::zero());
}

TEST_F(HelperLookupsTest, AnAddressWithoutANameKeepsTheHelper) {
  const auto lookups = Lookups();
  script().answer = [](const std::wstring& /*image*/) -> Answer {
    return SymbolReply(SymbolFailure{.error = Error::Win32(ERROR_MOD_NOT_FOUND, L"mock")});
  };
  for (int i = 0; i < 2; ++i) {
    const auto found = lookups->Find(Image(L"a.dll"), {});
    ASSERT_FALSE(found);
    EXPECT_EQ(found.error().code(), static_cast<std::uint32_t>(ERROR_MOD_NOT_FOUND));
  }
  EXPECT_EQ(script().started, 1);
  EXPECT_EQ(log().Count(L"WARN"), 0U);
}

// The file is known by its identity: a second name of it is refused too, another file is not.
TEST_F(HelperLookupsTest, AFileThatEndsAHelperIsNotReadAgain) {
  for (const HelperEnd end :
       {HelperEnd::kEnded, HelperEnd::kNoMemory, HelperEnd::kTimedOut, HelperEnd::kBrokenReply}) {
    const auto lookups = Lookups();
    const SymbolQuery bad = Image(L"bad.dll");
    const fs::path other_name = fs::path(bad.image).replace_filename(L"other name.dll");
    if (!fs::exists(other_name)) {
      fs::create_hard_link(bad.image, other_name);
    }
    const int started = script().started;
    const std::size_t warned = log().Count(L"its file is not read again in this run");
    script().answer = Ends(end);
    EXPECT_FALSE(lookups->Find(bad, {}));
    EXPECT_EQ(script().alive, 0);
    script().answer = Named;
    const int asked = script().asked;
    EXPECT_FALSE(lookups->Find(bad, {}));
    EXPECT_FALSE(lookups->Find({.image = other_name.wstring()}, {}));
    EXPECT_EQ(script().asked, asked);
    EXPECT_TRUE(ValueOf(lookups->Find(Image(L"good.dll"), {})));
    EXPECT_EQ(script().started, started + 2) << "a new helper for the next file";
    EXPECT_EQ(log().Count(L"its file is not read again in this run"), warned + 1);
    lookups->Stop();  // The workers hold `lookups`: its helper would count in the next round.
  }
  EXPECT_EQ(log().Count(L"bad.dll"), 0U) << "a path from a lookup in the log";
}

TEST_F(HelperLookupsTest, ARequestThatNeverArrivedDoesNotRefuseTheFile) {
  const auto lookups = Lookups();
  script().answer = Ends(HelperEnd::kNoRequest);
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_EQ(script().started, 2) << "one more try";
  EXPECT_EQ(log().Count(L"WARN"), 1U);
  script().answer = [](const std::wstring& /*image*/) -> Answer {
    return SymbolReply(
        SymbolFailure{.no_session = true, .error = Error::Win32(ERROR_ACCESS_DENIED, L"mock")});
  };
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_EQ(script().alive, 0) << "a helper without a session is ended";
  script().answer = Named;
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
}

// The helper ended after its answer, or an earlier file took it over: the next file is not blamed.
TEST_F(HelperLookupsTest, AFailureAfterAnotherFileIsTriedAgainInANewHelper) {
  int round = 0;
  for (const HelperEnd end :
       {HelperEnd::kEnded, HelperEnd::kNoMemory, HelperEnd::kBrokenReply, HelperEnd::kNoRequest}) {
    const auto lookups = Lookups();
    const SymbolQuery next = Image(L"next.dll");
    EXPECT_TRUE(ValueOf(lookups->Find(Image(L"first.dll"), {})));
    script().answer = [this, end](const std::wstring& /*image*/) {
      const HelperEnd now = end;  // The assignment destroys this function.
      script().answer = Named;
      return Ended(now);
    };
    const int started = script().started;
    EXPECT_TRUE(ValueOf(lookups->Find(next, {})));
    EXPECT_EQ(script().started, started + 1);
    EXPECT_EQ(script().alive, 1) << "the failed helper runs on";
    EXPECT_TRUE(ValueOf(lookups->Find(next, {}))) << "refused";
    EXPECT_EQ(log().Count(L"made again in a new helper"), static_cast<std::size_t>(++round));
    lookups->Stop();  // The workers hold `lookups`: its helper would count in the next round.
  }
  EXPECT_EQ(log().Count(L"WARN"), 0U);
}

// Both tries end by one deadline, and a file is not refused for want of time.
TEST_F(HelperLookupsTest, ASecondTryHasTheTimeThatIsLeft) {
  constexpr std::chrono::seconds kSpent{40};
  const auto lookups = LookupsByTheTestsClock();
  const SymbolQuery next = Image(L"next.dll");
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"first.dll"), {})));
  std::vector<std::chrono::milliseconds> bounds;
  script().answer = [this, &bounds, kSpent](const std::wstring& /*image*/) {
    bounds.push_back(script().bound);
    script().Pass(kSpent);
    return Ended(bounds.size() > 1 ? HelperEnd::kTimedOut : HelperEnd::kEnded);
  };
  EXPECT_FALSE(lookups->Find(next, {}));
  EXPECT_EQ(bounds, (std::vector<std::chrono::milliseconds>{kLookupBound, kLookupBound - kSpent}));
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 0U);
  script().answer = Named;
  EXPECT_TRUE(ValueOf(lookups->Find(next, {})));
}

TEST_F(HelperLookupsTest, WithoutTimeLeftThereIsNoSecondTry) {
  const auto lookups = LookupsByTheTestsClock();
  script().answer = [this](const std::wstring& /*image*/) {
    script().Pass(kLookupBound);
    return Ended(HelperEnd::kNoRequest);
  };
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_EQ(script().started, 1);
}

// Nothing was asked, so nothing failed: the helper serves the next lookup.
TEST_F(HelperLookupsTest, AStartThatTakesTheWholeTimeCountsForNothing) {
  const auto lookups = LookupsByTheTestsClock({.failures = 1});
  const SymbolQuery image = Image(L"a.dll");
  script().start_takes = kLookupBound;
  const auto late = lookups->Find(image, {});
  ASSERT_FALSE(late);
  EXPECT_EQ(late.error().code(), static_cast<std::uint32_t>(ERROR_TIMEOUT));
  EXPECT_EQ(script().asked, 0);
  EXPECT_EQ(log().Count(L"WARN"), 1U);
  EXPECT_TRUE(ValueOf(lookups->Find(image, {})));
  EXPECT_EQ(script().started, 1);
}

TEST_F(HelperLookupsTest, ATimeoutAfterASlowStartIsNotTheFilesButCounted) {
  constexpr std::chrono::seconds kSlow{50};
  const auto lookups = LookupsByTheTestsClock({.failures = 2});
  const SymbolQuery image = Image(L"a.dll");
  script().start_takes = kSlow;
  script().answer = [this](const std::wstring& /*image*/) {
    script().Pass(script().bound);
    return Ended(HelperEnd::kTimedOut);
  };
  EXPECT_FALSE(lookups->Find(image, {}));
  EXPECT_EQ(script().bound, std::chrono::milliseconds(kLookupBound - kSlow));
  EXPECT_EQ(script().alive, 0);
  EXPECT_EQ(log().Count(L"in this run"), 0U) << "refused";
  // The same with the whole time is the file's own.
  script().start_takes = {};
  EXPECT_FALSE(lookups->Find(image, {}));
  EXPECT_EQ(script().started, 2);
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 1U);
  EXPECT_EQ(log().Count(L"no symbol is looked up again in this run"), 1U)
      << "the first not counted";
}

// The time went by in a helper that other files had used.
TEST_F(HelperLookupsTest, AFileThatTimedOutBehindOthersGetsAHelperToItself) {
  const auto lookups = Lookups();
  const SymbolQuery slow = Image(L"slow.dll");
  const SymbolQuery other = Image(L"other.dll");
  EXPECT_TRUE(ValueOf(lookups->Find(other, {})));
  script().answer = Ends(HelperEnd::kTimedOut);
  EXPECT_FALSE(lookups->Find(slow, {}));
  EXPECT_EQ(script().started, 1) << "tried again at once";
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 0U);
  // Another file has the new helper before the slow one's next lookup.
  script().answer = Named;
  EXPECT_TRUE(ValueOf(lookups->Find(other, {})));
  script().answer = Ends(HelperEnd::kTimedOut);
  EXPECT_FALSE(lookups->Find(slow, {}));
  EXPECT_EQ(script().started, 3) << "not a helper of its own";
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 1U);
  script().answer = Named;
  const int asked = script().asked;
  EXPECT_FALSE(lookups->Find(slow, {}));
  EXPECT_EQ(script().asked, asked);
}

TEST_F(HelperLookupsTest, EndsWithoutAFileToBlameStopTheLookupsToo) {
  const auto lookups = Lookups();
  const SymbolQuery first = Image(L"first.dll");
  const SymbolQuery second = Image(L"second.dll");
  for (std::size_t end = 1; end <= kMostHelperFailures; ++end) {
    EXPECT_TRUE(ValueOf(lookups->Find(first, {}))) << end;
    script().answer = [this](const std::wstring& /*image*/) {
      Script& kept = script();  // The assignment destroys this function.
      kept.answer = Named;
      return Ended(HelperEnd::kEnded);
    };
    // The second try succeeds, until the last end.
    EXPECT_EQ(lookups->Find(second, {}).has_value(), end < kMostHelperFailures) << end;
  }
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 0U);
  EXPECT_EQ(log().Count(L"no symbol is looked up again in this run"), 1U);
  const auto stopped = lookups->Find(first, {});
  ASSERT_FALSE(stopped);
  EXPECT_EQ(stopped.error().code(), static_cast<std::uint32_t>(ERROR_IMPLEMENTATION_LIMIT));
}

TEST_F(HelperLookupsTest, ASecondFailureIsTheFilesOwn) {
  const auto lookups = Lookups();
  const SymbolQuery bad = Image(L"bad.dll");
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"good.dll"), {})));
  script().answer = Ends(HelperEnd::kEnded);
  EXPECT_FALSE(lookups->Find(bad, {}));
  EXPECT_EQ(script().started, 2);
  EXPECT_EQ(log().Count(L"WARN"), 1U);
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 1U);
  script().answer = Named;
  EXPECT_FALSE(lookups->Find(bad, {}));
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"good.dll"), {})));
}

// The same file twice in one helper: no other can be the cause.
TEST_F(HelperLookupsTest, AFileAloneInItsHelperIsBlamedAtOnce) {
  const auto lookups = Lookups();
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
  script().answer = Ends(HelperEnd::kEnded);
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_EQ(script().started, 1);
  EXPECT_EQ(log().Count(L"its file is not read again in this run"), 1U);
}

// The reply to its request could still come, and would be taken for the next one's.
TEST_F(HelperLookupsTest, AThrowEndsTheHelper) {
  const auto lookups = Lookups();
  script().answer = [](const std::wstring& /*image*/) -> Answer { throw std::bad_alloc(); };
  EXPECT_THROW(EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {})), std::bad_alloc);
  EXPECT_EQ(script().alive, 0);
  script().answer = Named;
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
}

TEST_F(HelperLookupsTest, FilesOfWindowsHaveAHelperOfTheirOwn) {
  const auto lookups = Lookups();
  EXPECT_TRUE(ValueOf(lookups->Find(WindowsImage(), {})));
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
  EXPECT_EQ(script().alive, 2);
  script().answer = [](const std::wstring& image) {
    return image.contains(L"ntdll") ? Named(image) : Ended(HelperEnd::kBrokenReply);
  };
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_EQ(script().alive, 1) << "one of the two ended";
  EXPECT_TRUE(ValueOf(lookups->Find(WindowsImage(), {})));
  EXPECT_EQ(script().started, 2) << "the helper for Windows' files was replaced";
}

TEST_F(HelperLookupsTest, FailuresCountForBothHelpersTogether) {
  const auto lookups = Lookups({.failures = 2});
  script().answer = Ends(HelperEnd::kEnded);
  EXPECT_FALSE(lookups->Find(WindowsImage(), {}));
  EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  EXPECT_FALSE(lookups->Find(Image(L"b.dll"), {}));
  EXPECT_EQ(script().started, 2);
  EXPECT_EQ(log().Count(L"no symbol is looked up again in this run"), 1U);
}

TEST_F(HelperLookupsTest, BothHelpersEndIdleAndAtTheShutdown) {
  const auto lookups =
      Lookups({.idle = std::chrono::milliseconds(1), .look = std::chrono::milliseconds(1)});
  EXPECT_TRUE(ValueOf(lookups->Find(WindowsImage(), {})));
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
  EXPECT_TRUE(script().ended.try_acquire_for(kBound));
  EXPECT_TRUE(script().ended.try_acquire_for(kBound));
  const auto stopped = Lookups();
  EXPECT_TRUE(ValueOf(stopped->Find(WindowsImage(), {})));
  EXPECT_TRUE(ValueOf(stopped->Find(Image(L"a.dll"), {})));
  EXPECT_EQ(script().alive, 2);
  stopped->Stop();
  EXPECT_EQ(script().alive, 0);
}

TEST_F(HelperLookupsTest, AnImageThatDoesNotOpenStartsNothingAndDoesNotCount) {
  const auto lookups = Lookups({.failures = 1});
  EXPECT_FALSE(lookups->Find({.image = Image(L"a.dll").image + L".missing"}, {}));
  EXPECT_EQ(script().started, 0);
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
}

TEST_F(HelperLookupsTest, AFolderOfBadFilesStartsFewHelpers) {
  const auto lookups = Lookups({.failures = kFailures});
  script().answer = Ends(HelperEnd::kEnded);
  constexpr int kFiles = 6;
  for (int i = 0; i < kFiles; ++i) {
    EXPECT_FALSE(lookups->Find(Image(std::to_wstring(i) + L".dll"), {}));
  }
  EXPECT_EQ(script().started, static_cast<int>(kFailures));
  EXPECT_EQ(log().Count(L"no symbol is looked up again in this run"), 1U);
}

TEST_F(HelperLookupsTest, AStartThatFailsCounts) {
  const auto lookups = Lookups({.failures = kFailures});
  script().start_fails = true;
  constexpr int kLookups = 5;
  for (int i = 0; i < kLookups; ++i) {
    EXPECT_FALSE(lookups->Find(Image(L"a.dll"), {}));
  }
  EXPECT_EQ(script().started, static_cast<int>(kFailures));
  EXPECT_EQ(log().Count(L"WARN symbol helper not started: "), kFailures);
}

TEST_F(HelperLookupsTest, AnIdleHelperEndsAndTheNextLookupStartsAnother) {
  const auto lookups =
      Lookups({.idle = std::chrono::milliseconds(1), .look = std::chrono::milliseconds(1)});
  for (int round = 1; round <= 2; ++round) {
    EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
    ASSERT_TRUE(script().ended.try_acquire_for(kBound));
    EXPECT_EQ(script().started, round);
  }
  EXPECT_EQ(log().Count(L"WARN"), 0U);
}

TEST_F(HelperLookupsTest, AHelperInUseIsNotIdle) {
  const auto lookups =
      Lookups({.idle = std::chrono::milliseconds(0), .look = std::chrono::milliseconds(1)});
  // Several looks later: a marker timer of the same period runs after them.
  std::counting_semaphore<> looks{0};
  const workers::TimerHandle marker =
      workers().Every(std::chrono::milliseconds(1), workers::Pool::kIo, L"marker",
                      [&looks](const std::stop_token& /*stop*/) { looks.release(); });
  int alive = 0;
  script().answer = [this, &looks, &alive](const std::wstring& image) {
    constexpr int kLooks = 5;
    for (int i = 0; i < kLooks; ++i) {
      EXPECT_TRUE(looks.try_acquire_for(kBound));
    }
    alive = script().alive;
    return Named(image);
  };
  EXPECT_TRUE(ValueOf(lookups->Find(Image(L"a.dll"), {})));
  EXPECT_EQ(alive, 1);
  marker.Cancel();
  workers().Shutdown(workers::Trigger::kRunEnd);
}

TEST_F(HelperLookupsTest, AfterTheShutdownNothingStartsAndNothingIsLogged) {
  const auto lookups = Lookups();
  script().answer = [&lookups](const std::wstring& /*image*/) {
    lookups->Stop();  // As the shutdown, during a lookup.
    return Ended(HelperEnd::kEnded);
  };
  const auto stopped = lookups->Find(Image(L"a.dll"), {});
  ASSERT_FALSE(stopped);
  EXPECT_EQ(stopped.error().code(), static_cast<std::uint32_t>(ERROR_CANCELLED));
  EXPECT_FALSE(lookups->Find(Image(L"b.dll"), {}));
  EXPECT_EQ(script().started, 1);
  EXPECT_EQ(script().alive, 0);
  EXPECT_EQ(log().Count(L"WARN"), 0U);
}

}  // namespace
}  // namespace qi::enrich
