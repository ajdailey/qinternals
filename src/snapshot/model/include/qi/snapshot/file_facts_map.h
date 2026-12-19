#pragma once

#include <cstdint>
#include <map>
#include <memory>

#include "qi/common/process_key.h"
#include "qi/enrich/file_facts.h"

namespace qi::snapshot {

// A row whose file was checked: a process, or with `base` one of its modules.
struct FileRowKey {
  ProcessKey process{};
  std::uint64_t base = 0;

  friend auto operator<=>(const FileRowKey&, const FileRowKey&) = default;
};

// What the checks found of each row's file so far; a row without an answer has no entry, and one
// with the answer to only some of the questions lacks the other facts. Never a null pointer.
using FileFactsMap = std::map<FileRowKey, std::shared_ptr<const enrich::FileFacts>>;

// `row`'s facts in `facts`; null when it has none, or for null `facts`.
[[nodiscard]] inline const enrich::FileFacts* FindFacts(const FileFactsMap* facts,
                                                        const FileRowKey& row) {
  if (facts == nullptr) {
    return nullptr;
  }
  const auto found = facts->find(row);
  return found == facts->end() ? nullptr : found->second.get();
}

}  // namespace qi::snapshot
