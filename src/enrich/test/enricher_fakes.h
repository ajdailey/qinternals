// Files for the enricher tests: their identity and what a check of them finds, set by the test. A
// check can be held, as by a server that does not answer.

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/signatures.h"
#include "qi/native/threads.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::test {

inline constexpr std::chrono::milliseconds kBound{30000};
inline constexpr std::uint32_t kErrorFileNotFound = 2;

// Polls `done` until it holds or kBound passes; returns its last value.
[[nodiscard]] inline bool WaitUntil(const std::function<bool()>& done) {
  const auto deadline = std::chrono::steady_clock::now() + kBound;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return done();
    }
    std::this_thread::yield();
  }
  return true;
}

// What Windows reports of a good signature whose certificates all have a revocation answer.
[[nodiscard]] inline native::SignatureFacts GoodFacts() {
  native::SignatureFacts facts;
  facts.has_signer = true;
  facts.signer = L"Mock Signer";
  facts.revocation_known = true;
  return facts;
}

// The same with no revocation data: code 0 all the same, as measured.
[[nodiscard]] inline native::SignatureFacts OfflineFacts() {
  native::SignatureFacts facts = GoodFacts();
  facts.chain_errors = native::kChainRevocationUnknown | native::kChainRevocationOffline;
  facts.revocation_known = false;
  return facts;
}

// The verdict in `facts`, and the version; empty ones when they are not there.
[[nodiscard]] inline Signature SignatureIn(const FileFacts& facts) {
  return facts.signature.value_or(Signature{});
}
[[nodiscard]] inline VersionFacts VersionIn(const FileFacts& facts) {
  return facts.version.value_or(VersionFacts{}).value_or(VersionFacts{});
}

// Whether this thread runs in background mode, which it cannot enter twice.
[[nodiscard]] inline bool InBackgroundMode() {
  const native::BackgroundModeScope probe;
  return !probe.active();
}

struct FakeFile {
  std::uint64_t id = 0;  // The file ID: two paths with one ID are one file.
  native::SignatureFacts online = GoodFacts();
  native::SignatureFacts cache_only = GoodFacts();
  bool written_meanwhile = false;  // Its identity differs after the check.
  bool throws = false;             // The signature check throws.
  // Held before the signature check until the semaphore is released once.
  std::shared_ptr<std::binary_semaphore> held{};
};

// The state a fake file shares with its source: a check left behind by the shutdown outlives both.
struct FakeCounts {
  std::atomic<int> opened{0};
  std::atomic<int> checked{0};
  std::atomic<int> entered{0};  // Checks begun, held ones included.
  // Calls for an open, an identity, a signature or a version, by the mode of their thread.
  std::atomic<int> in_background{0};
  std::atomic<int> in_foreground{0};

  void AddCall() { ++(InBackgroundMode() ? in_background : in_foreground); }
};

class FakeFiles final : public FileSource {
 public:
  void Set(const std::wstring& path, FakeFile file) {
    const std::scoped_lock lock(mutex_);
    files_.insert_or_assign(path, std::move(file));
  }
  [[nodiscard]] const FakeCounts& counts() const noexcept { return *counts_; }

  [[nodiscard]] Result<std::unique_ptr<SourceFile>> Open(const std::wstring& path) override {
    counts_->AddCall();
    const std::scoped_lock lock(mutex_);
    const auto found = files_.find(path);
    if (found == files_.end()) {
      return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock open"));
    }
    ++counts_->opened;
    return std::make_unique<OpenedFake>(found->second, counts_);
  }

 private:
  class OpenedFake final : public SourceFile {
   public:
    OpenedFake(FakeFile file, std::shared_ptr<FakeCounts> counts)
        : file_(std::move(file)), counts_(std::move(counts)) {}

    [[nodiscard]] Result<paths::FileIdentity> Identity() override {
      counts_->AddCall();
      paths::FileIdentity identity{.volume_serial = 1, .file_id = {}, .last_write = file_.id};
      identity.size = read_ && file_.written_meanwhile ? 2 : 1;
      return identity;
    }
    [[nodiscard]] Result<native::SignatureFacts> Signature(native::RevocationMode mode) override {
      counts_->AddCall();
      ++counts_->entered;
      if (file_.held) {
        file_.held->acquire();
      }
      read_ = true;
      if (file_.throws) {
        throw std::runtime_error("mock check");
      }
      ++counts_->checked;
      return mode == native::RevocationMode::kOnline ? file_.online : file_.cache_only;
    }
    [[nodiscard]] Result<VersionFacts> Version() override {
      counts_->AddCall();
      return VersionFacts{.company = L"Mock Company"};
    }

   private:
    FakeFile file_;
    std::shared_ptr<FakeCounts> counts_;
    bool read_ = false;
  };

  std::mutex mutex_;  // Guards files_.
  std::map<std::wstring, FakeFile> files_;
  std::shared_ptr<FakeCounts> counts_ = std::make_shared<FakeCounts>();
};

// One request's answer or error, and whether its `done` is gone.
class Answer {
 public:
  // Makes a `done`. `this` outlives it.
  [[nodiscard]] FileFactsDone Done() {
    return [this, gone = std::shared_ptr<void>(nullptr, [this](void*) { gone_ = true; })](
               const FileFactsResult& facts) {
      const std::scoped_lock lock(mutex_);
      if (facts) {
        facts_ = *facts;
      } else {
        error_ = facts.error();
      }
    };
  }
  // The facts; null when `done` got an error or was destroyed uncalled, or after kBound.
  [[nodiscard]] std::shared_ptr<const FileFacts> Wait() {
    static_cast<void>(WaitUntil([this] { return gone_.load(); }));
    const std::scoped_lock lock(mutex_);
    return facts_;
  }
  // The verdict; nullopt without an answer.
  [[nodiscard]] std::optional<Verdict> WaitVerdict() {
    const std::shared_ptr<const FileFacts> facts = Wait();
    return facts ? std::optional(SignatureIn(*facts).verdict) : std::nullopt;
  }
  // The error, once `done` is gone; nullopt without one.
  [[nodiscard]] std::optional<Error> WaitError() {
    static_cast<void>(Wait());
    const std::scoped_lock lock(mutex_);
    return error_;
  }
  [[nodiscard]] bool gone() const noexcept { return gone_; }

 private:
  std::atomic<bool> gone_{false};
  std::mutex mutex_;  // Guards the members below.
  std::shared_ptr<const FileFacts> facts_;
  std::optional<Error> error_;
};

}  // namespace qi::enrich::test
