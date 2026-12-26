#include "block_names.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "event_names.h"
#include "front_list.h"
#include "name_table.h"
#include "qi/capture/key_block_names.h"

namespace qi::capture::detail {
namespace {

[[nodiscard]] std::size_t TextBytes(const Name& name) noexcept {
  return name ? name->size() * sizeof(wchar_t) : 0;
}

// How many of `lives` were created by `time`.
[[nodiscard]] std::size_t CreatedBy(const FrontList<BlockNames::Life>& lives, std::int64_t time) {
  return static_cast<std::size_t>(
      std::ranges::upper_bound(lives, time, {}, &BlockNames::Life::created) - lives.begin());
}

}  // namespace

bool BlockNames::Add(std::uint64_t block, Life life) {
  auto known = blocks_.find(block);
  if (known == blocks_.end()) {
    if (blocks_.size() >= limits_.blocks) {
      ++refused_;
      return false;
    }
    known = blocks_.emplace(block, Lives{}).first;
  }
  if (text_bytes_ + TextBytes(life.name) > limits_.bytes) {
    ++refused_;
    life.name.reset();  // The life stays, so an earlier key's name ends.
  }
  text_bytes_ += TextBytes(life.name);
  Lives& lives = known->second;
  // The lives over before anything still asked for.
  while (CreatedBy(lives, pruned_) > 1) {
    RemoveFirst(lives);
  }
  ++places_;
  const auto after = static_cast<std::ptrdiff_t>(CreatedBy(lives, life.created));
  lives.Insert(lives.begin() + after, std::move(life));
  return true;
}

void BlockNames::RemoveFirst(Lives& lives) {
  text_bytes_ -= TextBytes(lives.front().name);
  places_ -= lives.Places();
  lives.DropFront();
  places_ += lives.Places();
}

void BlockNames::Created(const BlockAt& at, std::wstring name) {
  if (at.time < from_) {
    return;
  }
  Life life{.name = nullptr, .created = at.time};
  if (IsWholeKey(name)) {
    life.name = std::make_shared<const std::wstring>(std::move(name));
  }
  static_cast<void>(Add(at.block, std::move(life)));
}

void BlockNames::Deleted(const BlockAt& at) {
  auto known = blocks_.find(at.block);
  if (known == blocks_.end() || CreatedBy(known->second, at.time) == 0) {
    // The rundown can name the key it had.
    if (!awaits_rundown_ || at.time < from_ ||
        !Add(at.block, {.name = nullptr, .deleted = at.time})) {
      return;
    }
  } else {
    Life& life = known->second.At(CreatedBy(known->second, at.time) - 1);
    life.deleted = std::min(life.deleted, at.time);
  }
  deletes_.push_back(at);
}

std::size_t BlockNames::SetRundown(const std::vector<KeyBlockName>& names) {
  std::size_t taken = 0;
  if (!std::exchange(awaits_rundown_, false) || from_ != kBeforeCapture) {
    return taken;
  }
  for (const KeyBlockName& one : names) {
    if (!IsWholeKey(one.name)) {
      continue;
    }
    const auto known = blocks_.find(one.block);
    if (known != blocks_.end() && CreatedBy(known->second, one.time) != 0) {
      Life& life = known->second.front();
      const bool deleted_later = life.created == kBeforeCapture && life.deleted > one.time &&
                                 CreatedBy(known->second, one.time) == 1 && !life.name;
      if (deleted_later) {
        life.name = std::make_shared<const std::wstring>(one.name);
        text_bytes_ += TextBytes(life.name);
        ++taken;
      }
      continue;  // The events tell its key.
    }
    taken += Add(one.block, {.name = std::make_shared<const std::wstring>(one.name)}) ? 1U : 0U;
  }
  return taken;
}

void BlockNames::Restart(std::int64_t time) {
  blocks_ = {};
  deletes_ = {};
  text_bytes_ = 0;
  places_ = 0;
  from_ = std::max(from_, time);
}

std::optional<BlockNames::Life> BlockNames::At(const BlockAt& at) const {
  const auto known = blocks_.find(at.block);
  const std::size_t created = known != blocks_.end() ? CreatedBy(known->second, at.time) : 0;
  if (created == 0) {
    return std::nullopt;
  }
  const Life& life = known->second.At(created - 1);
  const bool over = life.deleted < at.time - slack_;
  return over || !life.name ? std::nullopt : std::optional<Life>(life);
}

void BlockNames::Prune(std::int64_t time) {
  if (awaits_rundown_) {
    return;  // It can list a block deleted since.
  }
  pruned_ = std::max(pruned_, time);
  for (; !deletes_.empty() && deletes_.front().time < pruned_ - slack_; deletes_.pop_front()) {
    const auto known = blocks_.find(deletes_.front().block);
    if (known == blocks_.end()) {
      continue;
    }
    Lives& lives = known->second;
    while (!lives.empty() && lives.front().deleted < pruned_ - slack_) {
      RemoveFirst(lives);
    }
    if (lives.empty()) {
      blocks_.erase(known);
    }
  }
}

std::size_t BlockNames::RetainedBytes() const noexcept {
  constexpr std::size_t kNode = 48;  // The table's node, and each name's control block and string.
  return (blocks_.size() * (kNode + sizeof(Lives))) + (places_ * (sizeof(Life) + kNode)) +
         text_bytes_ + (deletes_.size() * sizeof(BlockAt));
}

}  // namespace qi::capture::detail
