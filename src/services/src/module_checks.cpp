#include "module_checks.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "file_answers.h"
#include "qi/enrich/file_facts.h"
#include "qi/enrich/file_source.h"
#include "qi/paths/file_identity.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {
namespace {

[[nodiscard]] bool Verified(const FoundModule& module) {
  return module.facts && module.facts->signature &&
         module.facts->signature->verdict == enrich::Verdict::kVerified;
}

// Whether a check found no process or no mapping to read the file through: the process exited, its
// PID names another, or it unmapped the file.
[[nodiscard]] bool MappingGone(const Error& error) {
  constexpr std::array<std::uint32_t, 3> kGone{2, 5, 87};  // Not found, denied, no such process.
  return std::ranges::contains(kGone, error.code());
}
[[nodiscard]] bool MappingGone(const enrich::FileFacts& facts) {
  return facts.file && !*facts.file && MappingGone(facts.file->error());
}

// The facts of a row whose base maps another file than the one checked.
[[nodiscard]] FactsPointer ChangedFacts(native::RevocationMode mode) {
  constexpr std::uint32_t kErrorFileInvalid = 1006;  // ERROR_FILE_INVALID
  const Error error = Error::Win32(kErrorFileInvalid, L"another file is mapped at the base");
  return std::make_shared<const enrich::FileFacts>(enrich::FileFacts{
      .file = std::unexpected(error),
      .signature =
          enrich::Signature{
              .verdict = enrich::Verdict::kChanged, .mode = mode, .error = error.ToString()},
      .version = std::unexpected(error)});
}

// The answers to one request per target, at the priority `check` gives; the requests are dropped
// when the wait fails.
[[nodiscard]] Result<std::vector<FactsPointer>> CheckEach(
    enrich::Enricher& enricher, const ModuleCheck& check,
    const std::vector<enrich::FileTarget>& targets,
    const std::function<void(const ModuleCheckProgress&)>& progress, const std::stop_token& stop) {
  const auto answers = std::make_shared<FileAnswers>();
  std::vector<std::uint64_t> requests;
  requests.reserve(targets.size());
  for (std::size_t k = 0; k < targets.size(); ++k) {
    requests.push_back(enricher.Request(
        {.file = targets.at(k),
         .signature = true,
         .version = true,
         .mode = check.revocation,
         .priority = check.asked ? workers::Priority::kNormal : workers::Priority::kLazy},
        FileAnswers::Expect(answers, k)));
  }
  Result<std::vector<FactsPointer>> facts = answers->Wait(progress, stop);
  if (!facts) {
    for (const std::uint64_t request : requests) {
      enricher.Drop(request);
    }
  }
  return facts;
}

}  // namespace

std::wstring CheckedPath(const CheckedFile& file) {
  constexpr std::wstring_view kPrefix = L"\\\\?\\";  // Keeps a name as it is, a last dot too.
  // A driver's \??\X:\ path, by the drive letters of the whole computer, not this session's.
  constexpr std::wstring_view kSessionFolder = L"\\??\\";
  if (file.nt_path.starts_with(kSessionFolder)) {
    return std::wstring(kPrefix)
        .append(L"GLOBALROOT\\GLOBAL??\\")
        .append(std::wstring_view(file.nt_path).substr(kSessionFolder.size()));
  }
  if (!file.nt_path.empty()) {
    return std::wstring(kPrefix).append(L"GLOBALROOT").append(file.nt_path);
  }
  const std::wstring& path = file.path;
  return path.substr(0, 3).ends_with(L":\\") ? std::wstring(kPrefix).append(path) : path;
}

enrich::FileTarget TargetOf(const CheckedFile& file) {
  const bool mapped = !file.nt_path.empty();
  return {.path = CheckedPath(file),
          .process = !mapped || file.base ? file.process : std::nullopt,
          .base = mapped ? file.base : std::nullopt,
          .main_image = mapped && file.base && file.main_image,
          .data = mapped && file.base && file.data,
          .stated = !mapped && !file.process};
}

Result<void> CheckModules(enrich::Enricher& enricher, const ModuleCheck& check,
                          std::vector<FoundModule>& rows,
                          const std::function<void(const ModuleCheckProgress&)>& progress,
                          const std::stop_token& stop, const MappedNameOf& mapped_name) {
  // The files, by path compared exactly: a folder can tell names apart by case. Each is checked
  // through the mapping of its first row, whose rename shows to every process; when that process
  // exited or unmapped the file, through each next row's mapping in turn, and by its NT path alone
  // only when every row's is gone. A main image is checked by its own row: its image in memory is
  // compared for its process.
  struct File {
    std::vector<CheckedFile> tries;
    std::size_t next = 0;
  };
  std::vector<File> files;
  std::map<std::wstring, std::size_t> index;
  std::vector<std::optional<std::size_t>> file_of;  // Of each row; nullopt without a file.
  file_of.reserve(rows.size());
  for (const FoundModule& row : rows) {
    const CheckedFile checked = FileOf(row);
    if (checked.empty()) {
      file_of.emplace_back();
      continue;
    }
    const ProcessKey process = checked.process.value_or(ProcessKey{});
    const std::wstring key = checked.main_image ? std::format(L"{}\n{}.{}", CheckedPath(checked),
                                                              process.pid, process.create_time)
                                                : CheckedPath(checked);
    const auto [found, added] = index.try_emplace(key, files.size());
    if (added) {
      files.emplace_back();
    }
    file_of.emplace_back(found->second);
    std::vector<CheckedFile>& tries = files.at(found->second).tries;
    if (tries.empty() || checked.base) {
      tries.push_back(checked);
    }
  }
  for (File& file : files) {
    if (file.tries.front().base) {
      file.tries.push_back({.nt_path = file.tries.front().nt_path});
    }
  }
  std::vector<FactsPointer> answers(files.size());
  std::vector<std::size_t> pending(files.size());
  std::ranges::iota(pending, std::size_t{0});
  for (bool first = true; !pending.empty(); first = false) {
    std::vector<enrich::FileTarget> targets;
    targets.reserve(pending.size());
    for (const std::size_t pick : pending) {
      const File& file = files.at(pick);
      targets.push_back(TargetOf(file.tries.at(file.next)));
    }
    // Later rounds hold the few files whose process went: the count stays that of the first.
    const Result<std::vector<FactsPointer>> facts =
        CheckEach(enricher, check, targets,
                  first ? progress : std::function<void(const ModuleCheckProgress&)>(), stop);
    if (!facts) {
      return std::unexpected(facts.error());
    }
    std::vector<std::size_t> again;
    for (std::size_t k = 0; k < pending.size(); ++k) {
      File& file = files.at(pending.at(k));
      if (MappingGone(*facts->at(k)) && file.next + 1 < file.tries.size()) {
        ++file.next;
        again.push_back(pending.at(k));
      } else {
        answers.at(pending.at(k)) = facts->at(k);
      }
    }
    pending = std::move(again);
  }
  // The other rows of each file, which take its answer only while their bases map it.
  std::vector<std::vector<std::size_t>> others(files.size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::optional<std::size_t> file = file_of.at(i);
    if (!file) {
      continue;
    }
    rows.at(i).facts = answers.at(*file);
    const File& checked = files.at(*file);
    const CheckedFile own = FileOf(rows.at(i));
    if (own.base && own != checked.tries.at(checked.next)) {
      others.at(*file).push_back(i);
    }
  }
  // Rows on FAT or exFAT, where another file moved to the path takes the file's identity: each is
  // checked by itself.
  std::vector<std::size_t> own_checks;
  for (std::size_t file = 0; file < files.size() && mapped_name; ++file) {
    const enrich::FileFacts& facts = *answers.at(file);
    if (others.at(file).empty() || !facts.file || !*facts.file) {
      continue;
    }
    // With the file locked at its path, a base whose mapped name is that path maps this file. A
    // mapped data file takes no lock (enrich::FileTarget::data): its names are read as they are.
    std::vector<bool> bound(rows.size(), false);
    bool entry_place_ids = false;
    const auto read_names = [&] {
      for (const std::size_t i : others.at(file)) {
        const CheckedFile own = FileOf(rows.at(i));
        const Result<std::wstring> now = mapped_name(*own.process, *own.base);
        bound.at(i) = now ? *now == own.nt_path : MappingGone(now.error());
      }
    };
    const CheckedFile& first = files.at(file).tries.front();
    Result<void> locked;
    if (first.data) {
      read_names();
    } else {
      locked =
          enricher.WhileLocked(CheckedPath(first), [&](const enrich::FileSource::LockedFile& held) {
            entry_place_ids = held.entry_place_ids;
            if (!entry_place_ids && held.identity == **facts.file) {
              read_names();
            }
          });
    }
    if (locked && entry_place_ids) {
      own_checks.insert(own_checks.end(), others.at(file).begin(), others.at(file).end());
      continue;
    }
    for (const std::size_t i : others.at(file)) {
      if (!locked || !bound.at(i)) {
        rows.at(i).facts = ChangedFacts(check.revocation);
      }
    }
  }
  if (!own_checks.empty()) {
    std::vector<enrich::FileTarget> targets;
    targets.reserve(own_checks.size());
    for (const std::size_t i : own_checks) {
      targets.push_back(TargetOf(FileOf(rows.at(i))));
    }
    const Result<std::vector<FactsPointer>> facts = CheckEach(enricher, check, targets, {}, stop);
    if (!facts) {
      return std::unexpected(facts.error());
    }
    // A row whose process is gone keeps its file's answer, as a bound one does.
    for (std::size_t k = 0; k < own_checks.size(); ++k) {
      if (!MappingGone(*facts->at(k))) {
        rows.at(own_checks.at(k)).facts = facts->at(k);
      }
    }
  }
  // The exe's row of a process that renamed its file during the walk was checked as a module.
  for (FoundModule& row : rows) {
    if (row.row.main_image_unidentified && row.facts && row.facts->signature) {
      enrich::FileFacts facts = *row.facts;
      facts.signature->image = L"main image not identified";
      row.facts = std::make_shared<const enrich::FileFacts>(std::move(facts));
    }
  }
  if (check.unverified_only) {
    std::erase_if(rows, &Verified);
  }
  return {};
}

}  // namespace qi::services::detail
