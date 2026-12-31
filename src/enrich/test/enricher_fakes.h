// Files for the enricher tests: their identity and what a check of them finds, set by the test. A
// check can be held, as by a server that does not answer.

#pragma once

#include <algorithm>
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
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "qi/common/error.h"
#include "qi/common/expected.h"
#include "qi/common/process_key.h"
#include "qi/enrich/enricher.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/native/signatures.h"
#include "qi/native/threads.h"
#include "qi/paths/file_identity.h"

namespace qi::enrich::test {

inline constexpr std::chrono::milliseconds kBound{30000};
inline constexpr std::uint32_t kErrorFileNotFound = 2;
// The base FakeFiles::ProcessImage gives a patched image.
inline constexpr std::uint64_t kPatchedImage = 1;
// The base FakeFiles::ProcessImage gives an image that SourceFile::CompareImage fails for.
inline constexpr std::uint64_t kUncomparedImage = 2;
// The base FakeFiles::ProcessImage gives a mapping unmapped before its read.
inline constexpr std::uint64_t kUnmappedImage = 3;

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
  int locked_out = 0;              // WhileLocked fails with a sharing violation this many times.
  Result<bool> entry_place_ids = false;  // SourceFile::EntryPlaceIds: true on FAT.
  // Where a process's image in memory differs from this file; nullopt for none.
  std::optional<std::wstring> image_differs{};
  // When set, what SourceFile::CompareImage gives for an image at none of the bases above.
  std::function<Result<std::optional<std::wstring>>(const ImageMemory& memory)> compare{};
  bool throws = false;  // The signature check throws.
  std::optional<PackedSign> packed{};
  // Its name on its volume as an open reaches it; empty: the path opened. `live_name`, when set,
  // is read at each call instead: a rename the test makes.
  std::wstring name{};
  std::shared_ptr<std::wstring> live_name{};
  // Runs when WhileLocked locks this file, before `held`.
  std::function<void()> on_lock{};
  VersionFacts version{.company = L"Mock Company"};
  // Held before the signature check until the semaphore is released once.
  std::shared_ptr<std::binary_semaphore> held{};
};

// The state a fake file shares with its source: a check left behind by the shutdown outlives both.
struct FakeCounts {
  std::atomic<int> opened{0};
  std::atomic<int> checked{0};
  std::atomic<int> entered{0};  // Checks begun, held ones included.
  std::atomic<int> locked{0};   // WhileLocked calls.
  std::atomic<int> holding{0};  // WhileLocked calls running their `held`.
  std::atomic<int> locked_in_background{0};
  std::atomic<int> images_compared{0};  // ProcessImage calls.
  std::atomic<int> images_ended{0};     // SourceFile::EndImages calls.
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
  // What every path Set does not name that ends with `ending` is, each a file of its own.
  void SetEnding(std::wstring ending, FakeFile file) {
    const std::scoped_lock lock(mutex_);
    endings_.insert_or_assign(std::move(ending), std::move(file));
  }
  // What every path Set does not name is, each a file of its own.
  void SetEveryOther(FakeFile file) {
    const std::scoped_lock lock(mutex_);
    every_other_ = std::move(file);
  }
  // What ImagePath gives for `process`, one answer per call; the last one stays.
  void SetImage(const ProcessKey& process, std::vector<std::wstring> paths) {
    const std::scoped_lock lock(mutex_);
    images_.insert_or_assign(process, std::move(paths));
  }
  // Where ImagePath looks for a process SetImage did not name; nullopt for none.
  using ImageSource = std::function<std::optional<std::wstring>(const ProcessKey& process)>;
  void SetImageSource(ImageSource source) {
    const std::scoped_lock lock(mutex_);
    image_source_ = std::move(source);
  }
  // The image of `process` in memory differs from any file.
  void SetImagePatched(const ProcessKey& process) {
    const std::scoped_lock lock(mutex_);
    patched_images_.insert_or_assign(process, true);
  }
  // ProcessImage fails for `process` with `error`.
  void SetImageUnreadable(const ProcessKey& process, Error error) {
    const std::scoped_lock lock(mutex_);
    unreadable_images_.insert_or_assign(process, std::move(error));
  }
  // `process` maps no image of its file, and its PEB names a base that cannot be compared.
  void SetImageUnmapped(const ProcessKey& process) {
    const std::scoped_lock lock(mutex_);
    unmapped_images_.insert_or_assign(process, true);
  }
  // `process` maps its file once, and that image cannot be compared.
  void SetImageUncompared(const ProcessKey& process) {
    const std::scoped_lock lock(mutex_);
    uncompared_images_.insert_or_assign(process, true);
  }
  // What SecureProcess gives for `process`; false where not set.
  void SetSecure(const ProcessKey& process, Result<bool> secure) {
    const std::scoped_lock lock(mutex_);
    secure_.insert_or_assign(process, std::move(secure));
  }
  [[nodiscard]] Result<bool> SecureProcess(const ProcessKey& process) override {
    const std::scoped_lock lock(mutex_);
    const auto found = secure_.find(process);
    return found != secure_.end() ? found->second : false;
  }
  // ProcessImage gives `images` for `process`, before any other setting.
  void SetImages(const ProcessKey& process, std::vector<ImageMemory> images) {
    const std::scoped_lock lock(mutex_);
    set_images_.insert_or_assign(process, std::move(images));
  }
  [[nodiscard]] Result<std::vector<ImageMemory>> ProcessImage(
      const ProcessKey& process, const paths::FileIdentity& /*file*/, const std::wstring& /*name*/,
      const std::stop_token& /*stop*/) override {
    const std::scoped_lock lock(mutex_);
    ++counts_->images_compared;
    if (const auto found = set_images_.find(process); found != set_images_.end()) {
      return found->second;
    }
    if (const auto found = unreadable_images_.find(process); found != unreadable_images_.end()) {
      return std::unexpected(found->second);
    }
    if (unmapped_images_.contains(process)) {
      return std::vector<ImageMemory>{{.base = kUncomparedImage, .read = {}, .mapped = false}};
    }
    if (uncompared_images_.contains(process)) {
      return std::vector<ImageMemory>{{.base = kUncomparedImage, .read = {}}};
    }
    // The PEB's base, and a second mapping of the file: the patched one where set.
    return std::vector<ImageMemory>{
        {.base = 0, .read = {}},
        {.base = patched_images_.contains(process) ? kPatchedImage : 0, .read = {}}};
  }
  // What MappedPath gives for `base` of `process`, one answer per call; the last one stays.
  void SetMapped(const ProcessKey& process, std::uint64_t base, std::vector<std::wstring> paths) {
    const std::scoped_lock lock(mutex_);
    mapped_.insert_or_assign({process, base}, std::move(paths));
  }
  // Where MappedPath looks for a base SetMapped did not name.
  using MappedSource =
      std::function<Result<std::wstring>(const ProcessKey& process, std::uint64_t base)>;
  void SetMappedSource(MappedSource source) {
    const std::scoped_lock lock(mutex_);
    mapped_source_ = std::move(source);
  }
  // After its next open, `path` names `file`: a file put in the place of the one opened.
  void ReplaceAfterOpen(const std::wstring& path, FakeFile file) {
    const std::scoped_lock lock(mutex_);
    replacements_.insert_or_assign(path, std::move(file));
  }
  [[nodiscard]] const FakeCounts& counts() const noexcept { return *counts_; }
  // Every path opened, in order.
  [[nodiscard]] std::vector<std::wstring> opened() {
    const std::scoped_lock lock(mutex_);
    return opened_;
  }

  [[nodiscard]] Result<std::unique_ptr<SourceFile>> Open(const std::wstring& path) override {
    counts_->AddCall();
    const std::scoped_lock lock(mutex_);
    auto found = files_.find(path);
    const auto ending = std::ranges::find_if(
        endings_, [&path](const auto& item) { return path.ends_with(item.first); });
    if (found == files_.end() && (every_other_ || ending != endings_.end())) {
      constexpr std::uint64_t kFirstOther = 1'000'000;
      FakeFile other = ending != endings_.end() ? ending->second : *every_other_;
      other.id = kFirstOther + files_.size();
      found = files_.emplace(path, std::move(other)).first;
    }
    if (found == files_.end()) {
      return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock open"));
    }
    ++counts_->opened;
    opened_.push_back(path);
    FakeFile file = found->second;
    if (file.name.empty()) {
      file.name = path;
    }
    auto opened = std::make_unique<OpenedFake>(std::move(file), counts_);
    if (const auto replacement = replacements_.extract(path)) {
      found->second = replacement.mapped();
    }
    return opened;
  }
  [[nodiscard]] Result<void> WhileLocked(const std::wstring& path, const Held& held) override {
    LockedFile file;
    std::function<void()> on_lock;
    {
      const std::scoped_lock lock(mutex_);
      ++counts_->locked;
      counts_->locked_in_background += InBackgroundMode() ? 1 : 0;
      const auto found = files_.find(path);
      if (found == files_.end()) {
        return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock lock"));
      }
      if (found->second.locked_out > 0) {
        --found->second.locked_out;
        constexpr std::uint32_t kErrorSharingViolation = 32;
        return std::unexpected(Error::Win32(kErrorSharingViolation, L"mock lock"));
      }
      file = {.identity = {.volume_serial = 1,
                           .file_id = {},
                           .last_write = found->second.id,
                           .size = 1},
              .name = found->second.name.empty() ? path : found->second.name,
              .entry_place_ids = found->second.entry_place_ids.value_or(true)};
      on_lock = found->second.on_lock;
    }
    if (on_lock) {
      on_lock();
    }
    ++counts_->holding;
    held(file);
    --counts_->holding;
    return {};
  }
  [[nodiscard]] Result<std::wstring> MappedPath(const ProcessKey& process,
                                                std::uint64_t base) override {
    MappedSource source;
    {
      const std::scoped_lock lock(mutex_);
      const auto found = mapped_.find({process, base});
      if (found != mapped_.end() && !found->second.empty()) {
        std::wstring path = found->second.front();
        if (found->second.size() > 1) {
          found->second.erase(found->second.begin());
        }
        return path;
      }
      source = mapped_source_;
    }
    if (source) {
      return source(process, base);
    }
    return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock mapping"));
  }
  [[nodiscard]] Result<std::wstring> ImagePath(const ProcessKey& process) override {
    ImageSource source;
    {
      const std::scoped_lock lock(mutex_);
      source = image_source_;
    }
    std::optional<std::wstring> sourced = source ? source(process) : std::nullopt;
    const std::scoped_lock lock(mutex_);
    const auto found = images_.find(process);
    if (found == images_.end() || found->second.empty()) {
      if (sourced) {
        return *std::move(sourced);
      }
      return std::unexpected(Error::Win32(kErrorFileNotFound, L"mock process"));
    }
    std::wstring path = found->second.front();
    if (found->second.size() > 1) {
      found->second.erase(found->second.begin());
    }
    return path;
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
      return file_.version;
    }
    [[nodiscard]] Result<std::wstring> Name() override {
      return file_.live_name ? *file_.live_name : file_.name;
    }
    [[nodiscard]] Result<bool> EntryPlaceIds() override { return file_.entry_place_ids; }
    [[nodiscard]] Result<std::optional<std::wstring>> CompareImage(
        const ImageMemory& memory, const std::stop_token& /*stop*/) override {
      if (memory.base == kUncomparedImage) {
        constexpr std::uint32_t kErrorPartialCopy = 299;
        return std::unexpected(Error::Win32(kErrorPartialCopy, L"mock memory"));
      }
      if (memory.base == kUnmappedImage) {
        return std::unexpected(Error::Win32(kErrorMappingUnmapped, L"mock unmapped"));
      }
      if (memory.base == kPatchedImage) {
        return std::optional<std::wstring>(L"mock patch");
      }
      return file_.compare ? file_.compare(memory) : file_.image_differs;
    }
    void EndImages() noexcept override { ++counts_->images_ended; }
    [[nodiscard]] Result<std::optional<PackedSign>> Packed() override {
      counts_->AddCall();
      return file_.packed;
    }

   private:
    FakeFile file_;
    std::shared_ptr<FakeCounts> counts_;
    bool read_ = false;
  };

  std::mutex mutex_;  // Guards the members below.
  std::map<std::wstring, FakeFile> files_;
  std::map<std::wstring, FakeFile> replacements_;
  std::map<ProcessKey, std::vector<std::wstring>> images_;
  std::map<std::pair<ProcessKey, std::uint64_t>, std::vector<std::wstring>> mapped_;
  MappedSource mapped_source_;
  std::map<ProcessKey, Error> unreadable_images_;
  std::map<ProcessKey, bool> patched_images_;
  std::map<ProcessKey, bool> unmapped_images_;
  std::map<ProcessKey, bool> uncompared_images_;
  std::map<ProcessKey, std::vector<ImageMemory>> set_images_;
  std::map<ProcessKey, Result<bool>> secure_;
  ImageSource image_source_;
  std::vector<std::wstring> opened_;
  std::optional<FakeFile> every_other_;
  std::map<std::wstring, FakeFile> endings_;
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
