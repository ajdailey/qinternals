#pragma once

#include "qi/snapshot/arranged_rows.h"

namespace qi::snapshot {

// Orders and filters one snapshot for the Processes tab. Pure: equal requests give equal rows. Run
// it on a worker; a row costs a few string searches and its share of a sort.
//
// Tree: each row under its parent row, siblings by create time (Idle, System and Interrupts first,
// a row with an unknown create time last). A row whose parent is absent or left out goes to its
// nearest shown ancestor, or is a root; every member of a cycle of parent links is a root. With a
// filter, the matches and their ancestors, the ancestors that do not match dimmed.
// Flat: the matches by the column's value, a row without one last in both directions. By kSigner,
// the files without a trusted signature come before the others in ascending order, by verdict, and
// the others by signer. By kMemoryPercent, the private working set; by kNetwork, the send plus
// receive rate in `traffic`, and by kDisk, the read plus write rate in `disk`, a row it does not
// count, pseudo rows included, as 0 once the rates are known and without a value before. With
// `previous`, a process that left it since keeps its row and its place, exiting, and a child it
// leaves behind stays under it; pseudo rows are never new or exiting. Exiting rows are left out
// while their category is off. Equal values are ordered by ProcessKey. No recursion, so the depth
// of the tree is not bounded by the stack.
[[nodiscard]] ArrangedRows Arrange(const ArrangeRequest& request);

}  // namespace qi::snapshot
