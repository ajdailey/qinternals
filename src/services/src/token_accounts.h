#pragma once

#include <memory>

#include "qi/names/name_resolver.h"
#include "qi/snapshot/account_names.h"
#include "qi/snapshot/sources.h"
#include "qi/workers/workers.h"

namespace qi::services::detail {

// Account names of token users for the handle search, looked up on `qi-token-sid`
// (Workers::DedicatedAbandonable): LookupAccountSidW can wait on a domain controller past the
// shutdown's join bound and cannot be canceled. A search waits for a name until its stop token is
// requested, then names the token by its SID. Names are kept for the life of the object.
class TokenAccounts {
 public:
  TokenAccounts(workers::Workers& workers, snapshot::AccountLookup lookup);

  [[nodiscard]] names::AccountNameOf Callback() const;

 private:
  std::shared_ptr<snapshot::AccountNames> names_;
};

}  // namespace qi::services::detail
