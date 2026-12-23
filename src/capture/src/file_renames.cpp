#include "file_renames.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "qi/native/text.h"

namespace qi::capture::detail {
namespace {

// An object is brought up to date over this many renames of its file, the newest: a file renamed
// without end must not hold up the merge.
constexpr std::size_t kMostSteps = 256;

[[nodiscard]] std::size_t TextBytes(const Name& name) noexcept {
  return name ? name->size() * sizeof(wchar_t) : 0;
}

}  // namespace

const FileRenames::Step* FileRenames::At(std::uint32_t number) const {
  const std::uint32_t place = (number - first_) & kNumberMask;
  return number != kNoStep && place < steps_.size() ? &steps_.at(place) : nullptr;
}

void FileRenames::Add(std::uint64_t key, Name from, Name to, std::int64_t time) {
  if (key == 0) {
    return;
  }
  const auto number = static_cast<std::uint32_t>(
      (first_ + static_cast<std::uint32_t>(steps_.size())) & kNumberMask);
  text_bytes_ += TextBytes(from) + TextBytes(to);
  steps_.push_back({.key = key,
                    .from = std::move(from),
                    .to = std::move(to),
                    .time = time,
                    .previous = index_.Find(key).value_or(kNoStep)});
  index_.Set(key, number);
  while (steps_.size() > limits_.renames || (text_bytes_ > limits_.bytes && steps_.size() > 1)) {
    DropOldest();
    ++evicted_;
  }
}

void FileRenames::Erase(std::uint64_t key, std::int64_t time) {
  const std::optional<std::uint32_t> last = index_.Find(key);
  const Step* step = last ? At(*last) : nullptr;
  if (step != nullptr && step->key == key && step->time <= time) {
    index_.Erase(key);
  }
}

bool FileRenames::WasRenamedFrom(std::uint64_t key, std::wstring_view name) const {
  const std::optional<std::uint32_t> last = index_.Find(key);
  const Step* step = last ? At(*last) : nullptr;
  return step != nullptr && step->from && native::EqualsIgnoringCase(*step->from, name);
}

NameTable::Found FileRenames::After(std::uint64_t key, NameTable::Found known) const {
  const std::optional<std::uint32_t> last = index_.Find(key);
  const Step* step = last ? At(*last) : nullptr;
  if (step == nullptr || step->time <= known.time) {
    return known;
  }
  std::vector<const Step*> since;
  for (; step != nullptr && step->time > known.time && since.size() < kMostSteps;
       step = At(step->previous)) {
    since.push_back(step);
  }
  for (const Step* rename : since | std::views::reverse) {
    if (rename->from && known.name && !native::EqualsIgnoringCase(*rename->from, *known.name)) {
      continue;  // Another link's rename.
    }
    known = {.name = rename->to, .time = rename->time};
  }
  return known;
}

void FileRenames::DropOldest() {
  const Step& oldest = steps_.front();
  if (index_.Find(oldest.key) == std::optional(first_)) {
    index_.Erase(oldest.key);
  }
  text_bytes_ -= TextBytes(oldest.from) + TextBytes(oldest.to);
  steps_.pop_front();
  first_ = (first_ + 1) & kNumberMask;
}

}  // namespace qi::capture::detail
