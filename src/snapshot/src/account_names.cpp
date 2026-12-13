#include "qi/snapshot/account_names.h"

#include <wil/resource.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/exception_text.h"

namespace qi::snapshot {
namespace {

constexpr std::uint32_t kErrorLookupThrew = 1359;  // ERROR_INTERNAL_ERROR

}  // namespace

std::optional<Result<std::wstring>> AccountNames::Find(const native::UserSid& sid) {
  std::optional<Result<std::wstring>> name;
  bool inserted = false;
  {
    const std::scoped_lock lock(mutex_);
    const auto found = names_.try_emplace(sid.text);
    inserted = found.second;
    if (inserted) {
      pending_.push_back(sid);
    }
    name = found.first->second;
  }
  if (inserted) {
    queued_.notify_one();
  }
  return name;
}

std::optional<Result<std::wstring>> AccountNames::WaitFor(const native::UserSid& sid,
                                                          const std::stop_token& stop) {
  if (std::optional<Result<std::wstring>> known = Find(sid)) {
    return known;
  }
  std::unique_lock lock(mutex_);
  const auto found = [this, &sid] {
    const auto entry = names_.find(sid.text);
    return entry != names_.end() && entry->second.has_value();
  };
  if (!resolved_.wait(lock, stop, found)) {
    return std::nullopt;
  }
  return names_.at(sid.text);
}

bool AccountNames::HasPending() {
  const std::scoped_lock lock(mutex_);
  return !pending_.empty();
}

void AccountNames::ResolvePending(const std::stop_token& stop) {
  std::vector<native::UserSid> queued;
  {
    const std::scoped_lock lock(mutex_);
    queued.swap(pending_);
  }
  // Puts back every SID from `next` on when `stop` ends the loop.
  std::size_t next = 0;
  const auto requeue = wil::scope_exit([this, &queued, &next] {
    if (next < queued.size()) {
      const std::scoped_lock lock(mutex_);
      pending_.insert(pending_.end(),
                      std::make_move_iterator(queued.begin() + static_cast<std::ptrdiff_t>(next)),
                      std::make_move_iterator(queued.end()));
    }
  });
  for (; next < queued.size() && !stop.stop_requested(); ++next) {
    // A lookup that throws is that SID's failure; the loop goes on, so qi-sid keeps running.
    Result<std::wstring> name = [this, &queued, next]() -> Result<std::wstring> {
      try {
        return lookup_(queued.at(next).binary);
      } catch (...) {
        return std::unexpected(
            Error::Win32(kErrorLookupThrew, L"LookupAccountSidW: " + CurrentExceptionText()));
      }
    }();
    {
      const std::scoped_lock lock(mutex_);
      names_.insert_or_assign(queued.at(next).text, std::move(name));
    }
    resolved_.notify_all();
  }
}

void AccountNames::Run(const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    {
      std::unique_lock lock(mutex_);
      if (!queued_.wait(lock, stop, [this] { return !pending_.empty(); })) {
        return;  // Stop requested.
      }
    }
    ResolvePending(stop);
  }
}

}  // namespace qi::snapshot
