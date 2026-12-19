#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "qi/enrich/file_facts.h"
#include "qi/paths/file_identity.h"
#include "qi/services/checked_file.h"
#include "qi/services/file_facts_service.h"
#include "qi/snapshot/file_facts_map.h"

namespace qi::controllers {

// How long after its answer a question is asked again when another check can find something else
// (services::FileAnswer::lasting). After the last one the answer stays.
inline constexpr std::array<std::chrono::minutes, 2> kFileRechecks{std::chrono::minutes{1},
                                                                   std::chrono::minutes{10}};

// A row and its file.
struct FileRow {
  snapshot::FileRowKey key{};
  services::CheckedFile file{};
};

// What is known of the files of one list's rows: the lazy tier over a FileFactsFeed. It asks for
// what the list wants of the rows it needs, usually those on screen, and holds each answer by row,
// so a new snapshot asks nothing again. The version and the headers are asked for before the
// signatures, in requests of their own: a server that does not answer holds up the signature alone.
//
// - A row no longer needed has its requests dropped; its answers stay until its row is forgotten.
// - Inactive (a hidden list), it drops every request and asks nothing.
// - Each request has an id of its own, so an answer to a dropped one changes nothing.
// - A row whose file differs from the one asked about, which a reused base gives, starts again.
// - After Recheck, each needed row's file is opened for its identity alone (a lazy request for no
//   fact). The facts of another file are asked for again, while the row shows the old ones; those
//   the list does not want now, a result of Keep among them, are dropped. Same path, other file: a
//   DLL replaced between two loads at one base.
// - A signature checked without the servers is asked for again once the mode asks them; the other
//   way round it stands.
// - An answer that does not last is asked for again after each of kFileRechecks, while the row is
//   needed, at the next Show. A recheck dropped before its answer is not counted.
//
// Confined to the controller thread; the service outlives it.
class FileFactsTracker {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;
  // `changed` runs after each delivery that changed facts(), and gets whether a packer sign did.
  FileFactsTracker(services::FileFactsService& service, std::function<void(bool)> changed,
                   Clock clock = &std::chrono::steady_clock::now);
  FileFactsTracker(const FileFactsTracker&) = delete;
  FileFactsTracker& operator=(const FileFactsTracker&) = delete;
  FileFactsTracker(FileFactsTracker&&) = delete;
  FileFactsTracker& operator=(FileFactsTracker&&) = delete;
  ~FileFactsTracker() = default;

  // What the list wants of each row; what is already known of another want stays.
  void SetWants(const services::FileWants& wants);
  // Whether it asks at all, false at first.
  void SetActive(bool active);
  // The rows the list needs, the first ones first; a row without a file is left out.
  void Show(std::vector<FileRow> rows);
  // Forgets the rows `gone` holds for, given each row and the file it was asked about.
  void Forget(const std::function<bool(const FileRow&)>& gone);
  // The files may have changed: each row with facts has its file's identity read again once needed.
  void Recheck();
  // Forgets every signature, also those Keep gave.
  void ForgetSignatures();

  // The user asks for `file` itself: its lazy requests are dropped, and none follows until Release.
  void Hold(const services::CheckedFile& file);
  // What that check found of `row`, whatever the list wants.
  void Keep(const FileRow& row, const services::FileFactsPointer& facts);
  void Release();

  // The user stops what is asked now: those rows are not asked about again until SetWants changes
  // the wants, or AskAgain.
  void StopAsking();
  void AskAgain();

  // Immutable, replaced when a fact changes.
  [[nodiscard]] const std::shared_ptr<const snapshot::FileFactsMap>& facts() const noexcept {
    return facts_;
  }
  // The rows whose signature StopAsking stopped, in order.
  [[nodiscard]] std::vector<snapshot::FileRowKey> stopped() const;
  // The rows with a request open for a fact, and whether one is for a signature.
  [[nodiscard]] std::size_t left() const;
  [[nodiscard]] bool checks_signatures() const;

  // Shutdown step 1: every request dropped, and no answer applied from here on. Idempotent.
  void Stop();

 private:
  // The version and the headers, the signature, or the identity of one file.
  struct Question {
    std::uint64_t request = 0;  // The open one; 0 for none.
    services::FileWants asked{};
    std::chrono::steady_clock::time_point answered{};
    std::size_t rechecks = 0;
    bool rechecking = false;  // The open request is one of kFileRechecks.
    bool lasting = true;
    bool stopped = false;
    bool renew = false;                         // The file changed: asked again although answered.
    std::optional<paths::FileIdentity> file{};  // What the answer was read from.
  };
  struct Entry {
    services::CheckedFile file{};
    Question contents{};
    Question signature{};
    Question identity{};
    bool recheck = false;  // The identity is to be read.
  };
  enum class Part : std::uint8_t { kContents, kSignature, kIdentity };
  struct Asked {
    snapshot::FileRowKey row{};
    Part part = Part::kContents;
  };

  // What `part` of a row is wanted.
  [[nodiscard]] services::FileWants WantsOf(Part part) const;
  [[nodiscard]] static Question& QuestionOf(Entry& entry, Part part) {
    return part == Part::kContents    ? entry.contents
           : part == Part::kSignature ? entry.signature
                                      : entry.identity;
  }
  // Asks for the identity of every needed row that is to be rechecked.
  void AskIdentities();
  // Drops `entry`'s requests; a dropped identity request is asked for again later.
  void DropEntry(Entry& entry);
  // After the answer to an identity request: what changed is asked for again or dropped. True when
  // facts_ changed.
  [[nodiscard]] bool Compare(const snapshot::FileRowKey& row, Entry& entry,
                             const enrich::FileFacts& now, snapshot::FileFactsMap& facts);
  // Asks for `part` of every needed row that is due.
  void Ask(Part part);
  [[nodiscard]] bool Due(const snapshot::FileRowKey& row, const Question& question, Part part,
                         std::chrono::steady_clock::time_point now) const;
  void Update();
  void Drop(Question& question);
  void DropAll();
  void OnAnswers(const std::vector<services::FileAnswer>& answers);
  // Removes the facts `gone` holds for from facts_.
  void Erase(const std::function<bool(const snapshot::FileRowKey&)>& gone);
  // Whether `facts` hold an answer to `part`.
  [[nodiscard]] static bool Holds(const enrich::FileFacts& facts, Part part);

  std::function<void(bool)> changed_;
  Clock clock_;
  services::FileWants wants_;
  std::vector<FileRow> rows_;
  std::map<snapshot::FileRowKey, Entry> entries_;
  std::map<std::uint64_t, Asked> asked_;  // By request id.
  std::optional<services::CheckedFile> held_;
  std::shared_ptr<const snapshot::FileFactsMap> facts_ =
      std::make_shared<const snapshot::FileFactsMap>();
  std::uint64_t next_request_ = 1;
  bool active_ = false;
  bool stopped_ = false;
  std::unique_ptr<services::FileFactsFeed> feed_;  // Last: its answers use the members above.
};

}  // namespace qi::controllers
