#pragma once

#include "qi/common/expected.h"
#include "qi/native/etw_owners.h"

namespace qi::native {

// Adds the file system filter callback initiations to a running system-logger session: one FileIo
// event with opcode 96 per filter called before an operation. The group masks this sets have no
// public declaration. Their layout is checked on the session itself: the masks read back must hold
// the group just set. Fails with ERROR_NOT_SUPPORTED, or the call's error, where this Windows build
// does not take them; the session keeps its other events then.
[[nodiscard]] Result<void> EnableFilterEvents(const EtwSession& session);

}  // namespace qi::native
