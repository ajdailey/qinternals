#include "qi/ui/window_moves.h"

#include <windows.h>

namespace qi::ui {
namespace {

constexpr UINT kMoveOnly = SWP_NOZORDER | SWP_NOACTIVATE;

}  // namespace

bool WindowMoves::ApplyTogether() const {
  HDWP batch = BeginDeferWindowPos(static_cast<int>(moves_.size()));
  for (const Move& move : moves_) {
    if (batch == nullptr) {
      // EndDeferWindowPos must not follow a failed call, and no other call frees the batch.
      return false;
    }
    if (IsWindow(move.child) == FALSE) {
      continue;  // Windows would refuse the batch.
    }
    const RECT& place = move.place;
    batch = DeferWindowPos(batch, move.child, nullptr, place.left, place.top,
                           place.right - place.left, place.bottom - place.top, kMoveOnly);
  }
  return batch != nullptr && EndDeferWindowPos(batch) != FALSE;
}

void WindowMoves::Apply() const {
  if (ApplyTogether()) {
    return;
  }
  for (const Move& move : moves_) {
    const RECT& place = move.place;
    static_cast<void>(SetWindowPos(move.child, nullptr, place.left, place.top,
                                   place.right - place.left, place.bottom - place.top, kMoveOnly));
  }
}

}  // namespace qi::ui
