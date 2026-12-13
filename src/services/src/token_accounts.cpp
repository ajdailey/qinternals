#include "token_accounts.h"

#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

namespace qi::services::detail {

TokenAccounts::TokenAccounts(workers::Workers& workers, snapshot::AccountLookup lookup)
    : names_(std::make_shared<snapshot::AccountNames>(std::move(lookup))) {
  // The thread holds the names by shared_ptr: a lookup still blocked at shutdown outlives this.
  static_cast<void>(workers.DedicatedAbandonable(
      L"token-sid", [names = names_](const std::stop_token& stop) { names->Run(stop); }));
}

names::AccountNameOf TokenAccounts::Callback() const {
  return [names = names_](const native::UserSid& sid,
                          const std::stop_token& stop) -> std::optional<std::wstring> {
    std::optional<Result<std::wstring>> name = names->WaitFor(sid, stop);
    if (!name || !*name) {
      return std::nullopt;
    }
    return **std::move(name);
  };
}

}  // namespace qi::services::detail
