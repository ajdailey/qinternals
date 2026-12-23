#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "file_renames.h"
#include "name_table.h"
#include "qi/capture/open_objects.h"

namespace qi::capture::detail {

// The names of the capture's files and registry keys, kept as the records that set and end them
// come: a file object has a name from its create to its close, a file key until its name record is
// deleted, a key object until its close and a key control block until its delete. The open objects
// of the start come first. NT names throughout.
class EventNames {
 public:
  using Found = NameTable::Found;

  EventNames(const NameLimits& limits, const OpenObjects& open);

  // An operation's file: its file object's name, brought up to date with the file's renames, else
  // its file key's. Each learns the other's when `learn`. Two hard links share a key, so an object
  // keeps the name it was opened by whatever the key's is, but for a name of the open objects at
  // the start: a key's name learned since stands over it, as the object can have been closed and
  // reused before the sessions started.
  [[nodiscard]] Found File(std::uint64_t object, std::uint64_t key, bool learn);
  void SetFile(std::uint64_t object, std::uint64_t key, std::wstring path, std::int64_t time);
  // A rename through `object`, which had the name `from` (null when unknown). An empty `to`: no
  // record gave the new name, and none is better than the old one.
  void RenameFile(std::uint64_t object, std::uint64_t key, Name from, std::wstring to,
                  std::int64_t time);
  // The file object stands for no file: a create that failed, or a close.
  void EraseFile(std::uint64_t object, std::int64_t time) { objects_.Erase(object, time); }
  void SetFileKey(std::uint64_t key, std::wstring path, std::int64_t time);
  // The key's name `deleted` ended. A rename deletes the old name and creates the new one, so a
  // name the key has already left ends nothing. An empty one: the record had no name.
  void EraseFileKey(std::uint64_t key, std::wstring_view deleted, std::int64_t time);

  // A key object's name, else that of the key control block at the same address; a whole one of
  // either before a partial one.
  [[nodiscard]] Found Key(std::uint64_t object);
  void SetKey(std::uint64_t object, std::wstring name, std::int64_t time);
  void EraseKey(std::uint64_t object, std::int64_t time) { keys_.Erase(object, time); }
  void SetControlBlock(std::uint64_t block, std::wstring name, std::int64_t time);
  void EraseControlBlock(std::uint64_t block, std::int64_t time) { blocks_.Erase(block, time); }

  [[nodiscard]] std::uint64_t evicted() const noexcept {
    return objects_.evicted() + file_keys_.evicted() + keys_.evicted() + blocks_.evicted() +
           renames_.evicted();
  }
  [[nodiscard]] std::size_t RetainedBytes() const noexcept {
    return objects_.RetainedBytes() + file_keys_.RetainedBytes() + keys_.RetainedBytes() +
           blocks_.RetainedBytes() + renames_.RetainedBytes();
  }

 private:
  NameTable objects_;  // File objects.
  NameTable file_keys_;
  NameTable keys_;    // Key objects.
  NameTable blocks_;  // Key control blocks.
  FileRenames renames_{RenameLimits{}};
};

// Whether `name` is a key's whole name, from \REGISTRY down, and not the end of one.
[[nodiscard]] bool IsWholeKey(std::wstring_view name);

// `relative` under `base`; `relative` alone when it is a whole key name.
[[nodiscard]] std::wstring JoinKey(std::wstring_view base, std::wstring_view relative);
// The path a rename or link gives: `target` when absolute, else `target` beside `path`.
[[nodiscard]] std::wstring TargetPath(std::wstring_view path, std::wstring_view target);

}  // namespace qi::capture::detail
