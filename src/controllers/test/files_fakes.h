// A FileFactsService the tests answer through the ManualDispatcher as the real one posts, and a
// SignaturesView. They record the thread of every call (ThreadCheck, fakes.h).

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fakes.h"
#include "qi/common/expected.h"
#include "qi/controllers/signatures_controller.h"
#include "qi/enrich/file_facts.h"
#include "qi/native/values.h"
#include "qi/paths/file_identity.h"
#include "qi/services/busy.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/services/operation.h"
#include "qi/services/verdict_text.h"
#include "qi/test_support/manual_dispatcher.h"
#include "shell_fakes.h"

namespace qi::controllers {

// The facts of a file signed by `signer`, described as `signer` too.
[[nodiscard]] inline services::FileFactsPointer SignedFacts(
    const std::wstring& signer, native::RevocationMode mode = native::RevocationMode::kOnline) {
  return std::make_shared<const enrich::FileFacts>(enrich::FileFacts{
      .signature =
          enrich::Signature{.verdict = enrich::Verdict::kVerified, .mode = mode, .signer = signer},
      .version = enrich::VersionFacts{.description = signer}});
}

// `facts` as read from the file whose ID is `id`.
[[nodiscard]] inline services::FileFactsPointer FromFile(const services::FileFactsPointer& facts,
                                                         std::uint64_t id) {
  enrich::FileFacts read = *facts;
  read.file = paths::FileIdentity{.volume_serial = 1, .last_write = id};
  return std::make_shared<const enrich::FileFacts>(std::move(read));
}

// The signer and the description in `facts`; empty without them.
[[nodiscard]] inline std::wstring SignerIn(const enrich::FileFacts& facts) {
  return facts.signature.value_or(enrich::Signature{}).signer;
}
[[nodiscard]] inline std::wstring DescriptionIn(const enrich::FileFacts& facts) {
  return facts.version.value_or(enrich::VersionFacts{})
      .value_or(enrich::VersionFacts{})
      .description;
}

class FakeFileFactsService final : public services::FileFactsService {
 public:
  // A lazy request that is neither answered nor dropped.
  struct Open {
    std::uint64_t id = 0;
    services::CheckedFile file{};
    services::FileWants wants{};
  };

  FakeFileFactsService(ThreadCheck& check, test_support::ManualDispatcher& dispatcher)
      : check_(&check), dispatcher_(&dispatcher) {}

  [[nodiscard]] std::unique_ptr<services::FileFactsFeed> OpenFeed(Answers answers) override {
    check_->Check("OpenFeed");
    feeds_.push_back(std::make_shared<FeedState>(FeedState{.answers = std::move(answers)}));
    return std::make_unique<Feed>(*this, feeds_.back());
  }
  services::Ticket Verify(const services::CheckedFile& file, native::RevocationMode mode,
                          std::uint64_t generation, services::BusyGuard busy,
                          services::Completion<services::FileFactsPointer> done) override {
    check_->Check("Verify");
    verified_.emplace_back(file, mode);
    verify_.Take(generation, std::move(busy), std::move(done));
    return verify_.Ticket();
  }

  // The open requests of every feed, the oldest first.
  [[nodiscard]] std::vector<Open> open() const {
    std::vector<Open> all;
    for (const std::shared_ptr<FeedState>& feed : feeds_) {
      all.insert(all.end(), feed->open.begin(), feed->open.end());
    }
    std::ranges::sort(all, {}, &Open::id);
    return all;
  }
  // Their paths.
  [[nodiscard]] std::vector<std::wstring> paths() const {
    std::vector<std::wstring> all;
    for (const Open& request : open()) {
      all.push_back(request.file.path + request.file.nt_path);
    }
    return all;
  }
  // Requests ever made.
  [[nodiscard]] int requests() const noexcept { return requests_; }
  // Answers every open request whose path `facts` names in one delivery: the facts asked for alone.
  void Answer(const std::map<std::wstring, services::FileFactsPointer>& facts,
              bool lasting = true) {
    Deliver(facts, lasting, false);
  }
  // Answers the open identity requests (nothing wanted) whose path `facts` names.
  void AnswerIdentities(const std::map<std::wstring, services::FileFactsPointer>& facts) {
    Deliver(facts, true, true);
  }

  // Verify Signature: each file and its mode, and the one in flight.
  [[nodiscard]] const std::vector<std::pair<services::CheckedFile, native::RevocationMode>>&
  verified() const noexcept {
    return verified_;
  }
  [[nodiscard]] Pending<services::FileFactsPointer>& verify() noexcept { return verify_; }

 private:
  struct FeedState {
    Answers answers;
    std::vector<Open> open{};
  };
  class Feed final : public services::FileFactsFeed {
   public:
    Feed(FakeFileFactsService& service, std::shared_ptr<FeedState> state)
        : service_(&service), state_(std::move(state)) {}
    Feed(const Feed&) = delete;
    Feed& operator=(const Feed&) = delete;
    Feed(Feed&&) = delete;
    Feed& operator=(Feed&&) = delete;
    ~Feed() override {
      state_->answers = nullptr;
      state_->open.clear();
    }
    void Request(std::uint64_t id, const services::CheckedFile& file,
                 const services::FileWants& wants) override {
      service_->check_->Check("Request");
      ++service_->requests_;
      state_->open.push_back({.id = id, .file = file, .wants = wants});
    }
    void Drop(std::uint64_t id) override {
      service_->check_->Check("Drop");
      std::erase_if(state_->open, [id](const Open& request) { return request.id == id; });
    }

   private:
    FakeFileFactsService* service_;
    std::shared_ptr<FeedState> state_;
  };

  void Deliver(const std::map<std::wstring, services::FileFactsPointer>& facts, bool lasting,
               bool identities_only) {
    for (const std::shared_ptr<FeedState>& feed : feeds_) {
      std::vector<services::FileAnswer> batch;
      std::erase_if(feed->open, [&](const Open& request) {
        const auto found = facts.find(request.file.path + request.file.nt_path);
        if (found == facts.end() || (identities_only && request.wants.any())) {
          return false;
        }
        enrich::FileFacts asked;
        asked.file = found->second->file;
        asked.entry_place_ids = found->second->entry_place_ids;
        if (request.wants.signature) {
          asked.signature = found->second->signature;
          if (asked.signature) {
            asked.signature->mode = request.wants.mode;
          }
        }
        if (request.wants.version) {
          asked.version = found->second->version;
        }
        if (request.wants.packed) {
          asked.packed = found->second->packed
                             ? found->second->packed
                             : std::optional<Result<std::optional<enrich::PackedSign>>>(
                                   std::optional<enrich::PackedSign>());
        }
        batch.push_back({.request = request.id,
                         .facts = std::make_shared<const enrich::FileFacts>(std::move(asked)),
                         .lasting = lasting});
        return true;
      });
      if (!batch.empty()) {
        dispatcher_->Post(L"mock answers", [feed, batch] {
          if (feed->answers) {
            feed->answers(batch);
          }
        });
      }
    }
    static_cast<void>(dispatcher_->Drain());
  }

  ThreadCheck* check_;
  test_support::ManualDispatcher* dispatcher_;
  std::vector<std::shared_ptr<FeedState>> feeds_;
  int requests_ = 0;
  std::vector<std::pair<services::CheckedFile, native::RevocationMode>> verified_;
  Pending<services::FileFactsPointer> verify_;
};

class FakeSignaturesView final : public SignaturesView {
 public:
  explicit FakeSignaturesView(ThreadCheck& check) : check_(&check) {}
  void ShowSignaturesState(const SignaturesState& state) override {
    check_->Check("ShowSignaturesState");
    states_.push_back(state);
  }
  [[nodiscard]] const std::vector<SignaturesState>& states() const noexcept { return states_; }

 private:
  ThreadCheck* check_;
  std::vector<SignaturesState> states_;
};

// The words the tests read in a notice.
[[nodiscard]] inline services::VerdictWords MockVerdictWords() {
  services::VerdictWords words;
  words.verdicts.fill(L"mock verdict");
  words.verdicts.front() = L"verified";
  words.signed_by = L"{1}: {0}";
  return words;
}

}  // namespace qi::controllers
