#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <string_view>

#include "name_table.h"
#include "qi/capture/hash_index.h"

namespace qi::capture::detail {

// A file's rename. A null `from`: whatever name the file had. A null `to`: no record gave the new
// name.
struct FileRename {
  std::uint64_t key = 0;
  std::uint64_t object = 0;  // The file object it went through.
  Name from;
  Name to;
  std::int64_t time = 0;  // Its start,
  std::int64_t end = 0;   // and its completion, or a time by which it had happened.
};

struct RenameLimits {
  static constexpr std::size_t kRenames = 16384;
  static constexpr std::size_t kBytes = std::size_t{8} << 20;

  std::size_t renames = kRenames;
  std::size_t bytes = kBytes;  // Of their names' text.
};

// The files renamed during the capture, by file key. A rename through one file object changes the
// path of every other object open on that name, but not of an object opened by another hard link,
// which has the same key. Bounded: past a limit the oldest rename goes, counted. Not thread-safe.
class FileRenames {
 public:
  explicit FileRenames(const RenameLimits& limits) : limits_(limits) {}

  // Not before the key's earlier ones.
  void Add(const FileRename& rename);
  // The key's file is gone: a later file with the key was not renamed.
  void Erase(std::uint64_t key, std::int64_t time);
  // Whether the delete of the key's name `name` at `time` is its last rename's: it took that name
  // from the key, or the delete came inside it, where the name can have another spelling.
  [[nodiscard]] bool Deleted(std::uint64_t key, std::wstring_view name, std::int64_t time) const;
  // What `known`, the name of a file object of `key`, is after the renames since it was learned.
  // The name is null when the last one's is.
  [[nodiscard]] NameTable::Found After(std::uint64_t key, NameTable::Found known) const;

  [[nodiscard]] std::uint64_t evicted() const noexcept { return evicted_; }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return index_.RetainedBytes() + (steps_.size() * sizeof(Step)) + text_bytes_;
  }

 private:
  // A rename's number wraps past this, so that it fits the index.
  static constexpr std::uint32_t kNumberMask = std::numeric_limits<std::uint32_t>::max() >> 1U;
  static constexpr std::uint32_t kNoStep = std::numeric_limits<std::uint32_t>::max();

  struct Step {
    std::uint64_t key = 0;
    Name from;
    Name to;
    std::int64_t time = 0;
    std::int64_t end = 0;
    std::uint32_t previous = kNoStep;  // The key's rename before it, by number.
  };

  // The rename of that number; null for one gone.
  [[nodiscard]] const Step* At(std::uint32_t number) const;
  void DropOldest();

  RenameLimits limits_;
  HashIndex<std::uint64_t> index_;  // Each key's last rename, by number.
  std::deque<Step> steps_;
  std::uint32_t first_ = 0;  // The number of the front.
  std::size_t text_bytes_ = 0;
  std::uint64_t evicted_ = 0;
};

}  // namespace qi::capture::detail
