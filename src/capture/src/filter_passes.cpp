#include "filter_passes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace qi::capture::detail {

bool FilterPasses::Repeats(const RawRecord& record) {
  std::uint32_t slot = 0;
  if (const std::optional<std::uint32_t> known = index_.Find(record.tid)) {
    slot = *known;
    slots_.Touch(slot);
    const Pass& pass = passes_.at(slot);
    if (pass.irp == record.irp && pass.object == record.object && pass.major == record.info &&
        pass.first_routine != record.value) {
      return true;
    }
  } else {
    if (index_.size() >= threads_) {
      const std::uint32_t oldest = slots_.oldest();
      index_.Erase(passes_.at(oldest).tid);
      slots_.Release(oldest);
      ++evicted_;
    }
    slot = slots_.Acquire();
    passes_.resize(std::max(passes_.size(), std::size_t{slot} + 1));
    index_.Set(record.tid, slot);
  }
  passes_.at(slot) = {.irp = record.irp,
                      .object = record.object,
                      .first_routine = record.value,
                      .major = record.info,
                      .tid = record.tid};
  return false;
}

}  // namespace qi::capture::detail
