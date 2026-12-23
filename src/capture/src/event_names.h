#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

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

  // An operation's file: its file object's name, else its file key's. Each learns the other's.
  [[nodiscard]] Found File(std::uint64_t object, std::uint64_t key, bool learn);
  void SetFile(std::uint64_t object, std::uint64_t key, std::wstring path, std::int64_t time);
  // The file object stands for no file: a create that failed, or a close.
  void EraseFile(std::uint64_t object, std::int64_t time) { objects_.Erase(object, time); }
  void SetFileKey(std::uint64_t key, std::wstring path, std::int64_t time);
  void EraseFileKey(std::uint64_t key, std::int64_t time) { file_keys_.Erase(key, time); }

  // A key object's name, else that of the key control block at the same address.
  [[nodiscard]] Found Key(std::uint64_t object);
  void SetKey(std::uint64_t object, std::wstring name, std::int64_t time);
  void EraseKey(std::uint64_t object, std::int64_t time) { keys_.Erase(object, time); }
  void SetControlBlock(std::uint64_t block, std::wstring name, std::int64_t time);
  void EraseControlBlock(std::uint64_t block, std::int64_t time) { blocks_.Erase(block, time); }

  [[nodiscard]] std::uint64_t evicted() const noexcept {
    return objects_.evicted() + file_keys_.evicted() + keys_.evicted() + blocks_.evicted();
  }

 private:
  NameTable objects_;  // File objects.
  NameTable file_keys_;
  NameTable keys_;    // Key objects.
  NameTable blocks_;  // Key control blocks.
};

// `relative` under `base`; `relative` alone when it is a whole key name.
[[nodiscard]] std::wstring JoinKey(std::wstring_view base, std::wstring_view relative);
// The path a rename or link gives: `target` when absolute, else `target` beside `path`.
[[nodiscard]] std::wstring TargetPath(std::wstring_view path, std::wstring_view target);

}  // namespace qi::capture::detail
