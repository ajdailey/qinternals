#include "qi/controllers/file_facts_tracker.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "qi/enrich/file_facts.h"
#include "qi/paths/file_identity.h"
#include "qi/services/file_facts_service.h"
#include "qi/snapshot/file_facts_map.h"

namespace qi::controllers {
namespace {

using snapshot::FileFactsMap;
using snapshot::FileRowKey;

// Whether a row shows another packer sign, or another reason for none.
[[nodiscard]] bool PackedChanged(const enrich::FileFacts* before, const enrich::FileFacts& after) {
  const auto shown = [](const enrich::FileFacts* facts) {
    return facts != nullptr && facts->packed && (!*facts->packed || (*facts->packed)->has_value());
  };
  return shown(before) != shown(&after) || (shown(&after) && before->packed != after.packed);
}

}  // namespace

FileFactsTracker::FileFactsTracker(services::FileFactsService& service,
                                   std::function<void(bool)> changed, Clock clock)
    : changed_(std::move(changed)),
      clock_(std::move(clock)),
      feed_(service.OpenFeed(
          [this](const std::vector<services::FileAnswer>& answers) { OnAnswers(answers); })) {}

void FileFactsTracker::SetWants(const services::FileWants& wants) {
  if (wants == wants_) {
    return;
  }
  const bool mode_changed = wants.mode != wants_.mode;
  wants_ = wants;
  for (auto& [row, entry] : entries_) {
    entry.contents.stopped = false;
    entry.signature.stopped = false;
    if (mode_changed) {
      entry.signature.rechecks = 0;  // Another question. Ask drops what the old mode asked.
    }
    for (const Part part : {Part::kContents, Part::kSignature}) {
      if (!WantsOf(part).any()) {
        Drop(QuestionOf(entry, part));
        QuestionOf(entry, part).renew = false;
      }
    }
  }
  Update();
}

void FileFactsTracker::SetActive(bool active) {
  if (active == active_) {
    return;
  }
  active_ = active;
  if (!active_) {
    DropAll();
  }
  Update();
}

void FileFactsTracker::Show(std::vector<FileRow> rows) {
  std::erase_if(rows, [](const FileRow& row) { return row.file.empty(); });
  rows_ = std::move(rows);
  std::set<FileRowKey> needed;
  for (const FileRow& row : rows_) {
    needed.insert(row.key);
  }
  for (auto& [row, entry] : entries_) {
    if (!needed.contains(row)) {
      DropEntry(entry);
    }
  }
  Update();
}

void FileFactsTracker::Forget(const std::function<bool(const FileRow&)>& gone) {
  std::set<FileRowKey> erased;
  std::erase_if(entries_, [this, &gone, &erased](auto& item) {
    if (!gone({.key = item.first, .file = item.second.file})) {
      return false;
    }
    DropEntry(item.second);
    erased.insert(item.first);
    return true;
  });
  std::erase_if(rows_, [&erased](const FileRow& row) { return erased.contains(row.key); });
  if (!erased.empty()) {
    Erase([&erased](const FileRowKey& row) { return erased.contains(row); });
  }
}

void FileFactsTracker::Recheck() {
  for (auto& [row, entry] : entries_) {
    entry.recheck = entry.recheck || snapshot::FindFacts(facts_.get(), row) != nullptr;
  }
}

void FileFactsTracker::ForgetSignatures() {
  auto kept = std::make_shared<FileFactsMap>();
  for (const auto& [row, facts] : *facts_) {
    enrich::FileFacts others = *facts;
    others.signature.reset();
    kept->emplace(row, std::make_shared<const enrich::FileFacts>(std::move(others)));
  }
  facts_ = std::move(kept);
  for (auto& [row, entry] : entries_) {
    Drop(entry.signature);
    entry.signature = {};
  }
}

std::vector<FileRowKey> FileFactsTracker::stopped() const {
  std::vector<FileRowKey> rows;
  for (const auto& [row, entry] : entries_) {
    if (entry.signature.stopped) {
      rows.push_back(row);  // In order: entries_ is a map.
    }
  }
  return rows;
}

void FileFactsTracker::Hold(const services::CheckedFile& file) {
  held_ = file;
  for (auto& [row, entry] : entries_) {
    if (entry.file == file) {
      DropEntry(entry);
    }
  }
}

void FileFactsTracker::Keep(const FileRow& row, const services::FileFactsPointer& facts) {
  if (stopped_ || !facts) {
    return;
  }
  Entry& entry = entries_[row.key];
  enrich::FileFacts merged;
  if (entry.file == row.file) {
    if (const enrich::FileFacts* known = snapshot::FindFacts(facts_.get(), row.key)) {
      merged = *known;
    }
  } else {
    DropEntry(entry);
    entry = {.file = row.file};
  }
  merged.signature = facts->signature ? facts->signature : merged.signature;
  merged.version = facts->version ? facts->version : merged.version;
  const std::optional<paths::FileIdentity> file =
      facts->file && *facts->file ? std::optional(**facts->file) : std::nullopt;
  // The user's check stands: no recheck of kFileRechecks follows it.
  Drop(entry.signature);
  entry.signature = {.file = file};
  if (facts->version) {
    Drop(entry.contents);
    entry.contents.renew = false;
    entry.contents.file = file;
  }
  auto next = std::make_shared<FileFactsMap>(*facts_);
  next->insert_or_assign(row.key, std::make_shared<const enrich::FileFacts>(std::move(merged)));
  facts_ = std::move(next);
}

void FileFactsTracker::Release() {
  held_.reset();
  Update();
}

void FileFactsTracker::StopAsking() {
  for (auto& [row, entry] : entries_) {
    for (Question* question : {&entry.contents, &entry.signature}) {
      question->stopped = question->stopped || question->request != 0;
      Drop(*question);
    }
  }
}

void FileFactsTracker::AskAgain() {
  for (auto& [row, entry] : entries_) {
    entry.contents.stopped = false;
    entry.signature.stopped = false;
  }
  Update();
}

std::size_t FileFactsTracker::left() const {
  return static_cast<std::size_t>(std::ranges::count_if(entries_, [](const auto& item) {
    return item.second.contents.request != 0 || item.second.signature.request != 0;
  }));
}

bool FileFactsTracker::checks_signatures() const {
  return std::ranges::any_of(entries_,
                             [](const auto& item) { return item.second.signature.request != 0; });
}

void FileFactsTracker::Stop() {
  if (stopped_) {
    return;
  }
  stopped_ = true;
  DropAll();
}

services::FileWants FileFactsTracker::WantsOf(Part part) const {
  return part == Part::kContents
             ? services::FileWants{.version = wants_.version, .packed = wants_.packed}
             : services::FileWants{.signature = wants_.signature, .mode = wants_.mode};
}

bool FileFactsTracker::Due(const FileRowKey& row, const Question& question, Part part,
                           std::chrono::steady_clock::time_point now) const {
  const services::FileWants wants = WantsOf(part);
  if (question.stopped || (question.request != 0 && question.asked == wants)) {
    return false;
  }
  if (question.renew || !services::Answered(snapshot::FindFacts(facts_.get(), row), wants)) {
    return true;
  }
  return !question.lasting && question.rechecks < kFileRechecks.size() &&
         now - question.answered >= kFileRechecks.at(question.rechecks);
}

void FileFactsTracker::Update() {
  if (stopped_ || !active_) {
    return;
  }
  for (const FileRow& row : rows_) {
    Entry& entry = entries_[row.key];
    if (entry.file != row.file) {
      DropEntry(entry);
      const bool known = !entry.file.empty();
      entry = {.file = row.file};
      if (known) {
        Erase([&row](const FileRowKey& key) { return key == row.key; });
      }
    }
  }
  AskIdentities();
  Ask(Part::kContents);
  Ask(Part::kSignature);
}

void FileFactsTracker::AskIdentities() {
  for (const FileRow& row : rows_) {
    Entry& entry = entries_.at(row.key);
    if (!entry.recheck || entry.identity.request != 0 || row.file == held_) {
      continue;
    }
    entry.recheck = false;
    const std::uint64_t request = next_request_++;
    asked_.emplace(request, Asked{.row = row.key, .part = Part::kIdentity});
    entry.identity.request = request;
    feed_->Request(request, row.file, {});
  }
}

void FileFactsTracker::DropEntry(Entry& entry) {
  Drop(entry.contents);
  Drop(entry.signature);
  if (entry.identity.request != 0) {
    Drop(entry.identity);
    entry.recheck = true;
  }
}

void FileFactsTracker::Ask(Part part) {
  const services::FileWants wants = WantsOf(part);
  if (!wants.any()) {
    return;
  }
  const std::chrono::steady_clock::time_point now = clock_();
  for (const FileRow& row : rows_) {
    Question& question = QuestionOf(entries_.at(row.key), part);
    if (row.file == held_ || !Due(row.key, question, part, now)) {
      continue;
    }
    Drop(question);
    question.rechecking =
        !question.renew && services::Answered(snapshot::FindFacts(facts_.get(), row.key), wants);
    const std::uint64_t request = next_request_++;
    asked_.emplace(request, Asked{.row = row.key, .part = part});
    question.request = request;
    question.asked = wants;
    feed_->Request(request, row.file, wants);
  }
}

void FileFactsTracker::Drop(Question& question) {
  if (question.request != 0) {
    feed_->Drop(question.request);
    asked_.erase(question.request);
    question.request = 0;
    question.rechecking = false;
  }
}

void FileFactsTracker::DropAll() {
  for (auto& [row, entry] : entries_) {
    DropEntry(entry);
  }
}

void FileFactsTracker::OnAnswers(const std::vector<services::FileAnswer>& answers) {
  if (stopped_) {
    return;
  }
  auto next = std::make_shared<FileFactsMap>(*facts_);
  bool changed = false;
  bool packed = false;
  bool renewed = false;
  const std::chrono::steady_clock::time_point now = clock_();
  for (const services::FileAnswer& answer : answers) {
    const auto asked = asked_.extract(answer.request);
    if (!asked) {
      continue;  // Dropped meanwhile.
    }
    const auto& [row, part] = asked.mapped();
    Entry& entry = entries_.at(row);
    Question& question = QuestionOf(entry, part);
    question.request = 0;
    if (part == Part::kIdentity) {
      const bool before = changed;
      changed = Compare(row, entry, *answer.facts, *next) || before;
      renewed = renewed || entry.contents.renew || entry.signature.renew;
      continue;
    }
    question.answered = now;
    question.lasting = answer.lasting;
    question.rechecks += std::exchange(question.rechecking, false) ? 1 : 0;
    question.renew = false;
    question.file = answer.facts->file && *answer.facts->file ? std::optional(**answer.facts->file)
                                                              : std::nullopt;
    const enrich::FileFacts* known = snapshot::FindFacts(next.get(), row);
    enrich::FileFacts merged = known != nullptr ? *known : enrich::FileFacts{};
    merged.signature = answer.facts->signature ? answer.facts->signature : merged.signature;
    merged.version = answer.facts->version ? answer.facts->version : merged.version;
    merged.packed = answer.facts->packed ? answer.facts->packed : merged.packed;
    packed = packed || PackedChanged(known, merged);
    changed = true;
    next->insert_or_assign(row, std::make_shared<const enrich::FileFacts>(std::move(merged)));
  }
  if (changed) {
    facts_ = std::move(next);
  }
  if (renewed) {
    Update();
  }
  if (changed && changed_) {
    changed_(packed);
  }
}

bool FileFactsTracker::Holds(const enrich::FileFacts& facts, Part part) {
  return part == Part::kSignature ? facts.signature.has_value()
                                  : facts.version.has_value() || facts.packed.has_value();
}

bool FileFactsTracker::Compare(const FileRowKey& row, Entry& entry, const enrich::FileFacts& now,
                               FileFactsMap& facts) {
  const enrich::FileFacts* known = snapshot::FindFacts(&facts, row);
  if (known == nullptr) {
    return false;
  }
  enrich::FileFacts kept = *known;
  bool changed = false;
  for (const Part part : {Part::kContents, Part::kSignature}) {
    Question& question = QuestionOf(entry, part);
    // On FAT every identity answer differs (services::SameFile): a check still open stands, so one
    // slower than the rechecks still answers.
    if (!Holds(kept, part) || services::SameFile(question.file, now) ||
        (now.entry_place_ids && question.request != 0)) {
      continue;
    }
    Drop(question);
    question.rechecks = 0;
    if (WantsOf(part).any()) {
      question.renew = true;  // The old facts show until the answer.
      continue;
    }
    if (part == Part::kSignature) {
      kept.signature.reset();
    } else {
      kept.version.reset();
      kept.packed.reset();
    }
    changed = true;
  }
  if (changed && !kept.signature && !kept.version && !kept.packed) {
    facts.erase(row);
  } else if (changed) {
    facts.insert_or_assign(row, std::make_shared<const enrich::FileFacts>(std::move(kept)));
  }
  return changed;
}

void FileFactsTracker::Erase(const std::function<bool(const FileRowKey&)>& gone) {
  auto kept = std::make_shared<FileFactsMap>(*facts_);
  if (std::erase_if(*kept, [&gone](const auto& item) { return gone(item.first); }) > 0) {
    facts_ = std::move(kept);
  }
}

}  // namespace qi::controllers
